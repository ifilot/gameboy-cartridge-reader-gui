/****************************************************************************
 *                                                                          *
 *   GBCR                                                                   *
 *   Copyright (C) 2021 Ivo Filot <ivo@ivofilot.nl>                         *
 *                                                                          *
 *   This program is free software: you can redistribute it and/or modify   *
 *   it under the terms of the GNU Lesser General Public License as         *
 *   published by the Free Software Foundation, either version 3 of the     *
 *   License, or (at your option) any later version.                        *
 *                                                                          *
 *   This program is distributed in the hope that it will be useful,        *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of         *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the          *
 *   GNU General Public License for more details.                           *
 *                                                                          *
 *   You should have received a copy of the GNU General Public license      *
 *   along with this program.  If not, see <https://www.gnu.org/licenses/>. *
 *                                                                          *
 ****************************************************************************/

#include "firmwareupdate.h"
#include "serial_interface.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace firmware {
namespace {
struct Cancelled {};

constexpr quint16 reader_vid = 0x2341, reader_pid = 0x0036;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
}

Image parse_hex(const QByteArray& text)
{
    static const QRegularExpression record(QStringLiteral("^:([0-9A-Fa-f]{2})+$"));
    QByteArray flash(application_size, '\xff');
    int used = 0, line_number = 0;
    quint32 base = 0;
    bool end = false;
    for (const auto& raw : text.split('\n')) {
        ++line_number;
        const auto line = raw.trimmed();
        if (line.isEmpty()) continue;
        if (end) fail(QStringLiteral("The file has data after its end record (line %1).").arg(line_number));
        if (!record.match(QString::fromLatin1(line)).hasMatch() || line.size() < 11)
            fail(QStringLiteral("Line %1 is not an Intel HEX record: this is not a firmware HEX file.").arg(line_number));
        const auto bytes = QByteArray::fromHex(line.mid(1));
        quint8 sum = 0;
        for (const char byte : bytes) sum = quint8(sum + quint8(byte));
        const int count = quint8(bytes[0]);
        if (sum || bytes.size() != count + 5)
            fail(QStringLiteral("Line %1 of the file is damaged (checksum or length). Download it again.").arg(line_number));
        const quint32 offset = (quint32(quint8(bytes[1])) << 8) | quint8(bytes[2]);
        const quint32 value = count >= 2 ? (quint32(quint8(bytes[4])) << 8) | quint8(bytes[5]) : 0;
        switch (quint8(bytes[3])) {
        case 0x00: {
            const quint32 address = base + offset;
            if (address + quint32(count) > quint32(application_size))
                fail(QStringLiteral("The firmware does not fit below the bootloader: it has data at 0x%1, "
                    "and at most %2 bytes (0x0000-0x6FFF) can be used.").arg(address, 4, 16, QLatin1Char('0')).arg(application_size));
            std::copy(bytes.begin() + 4, bytes.begin() + 4 + count, flash.begin() + address);
            used = std::max(used, int(address) + count);
            break;
        }
        case 0x01: end = true; break;
        case 0x02: base = value << 4; break;   // extended segment address
        case 0x04: base = value << 16; break;  // extended linear address
        case 0x03: case 0x05: break;           // start address: not used by AVR
        default: fail(QStringLiteral("Line %1 has an unknown record type.").arg(line_number));
        }
    }
    if (!end) fail(QStringLiteral("The file has no end record: it is incomplete. Download it again."));
    if (!used) fail(QStringLiteral("The file contains no firmware."));
    flash.truncate(used);
    if (flash.size() < 4 || quint8(flash[0]) != 0x0c || quint8(flash[1]) != 0x94)
        fail(QStringLiteral("This is not ATmega32U4 firmware: it has no interrupt vector table at address 0."));
    const auto at = flash.indexOf("GBCR-AVR-V");
    if (at < 0) fail(QStringLiteral("This is not Game Boy Cartridge Reader firmware: it has no GBCR-AVR identity."));
    qsizetype stop = at + 10;
    while (stop < flash.size() && stop < at + 16 && (std::isdigit(quint8(flash[stop])) || flash[stop] == '.')) ++stop;
    Image image;
    image.data = flash;
    image.version = QVersionNumber::fromString(QString::fromLatin1(flash.mid(at + 10, stop - at - 10)));
    if (image.version.segmentCount() != 3) fail(QStringLiteral("The firmware's version cannot be read."));
    return image;
}

QList<Release> parse_releases(const QByteArray& json, int major)
{
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isArray())
        fail(QStringLiteral("The release list could not be read."));
    static const QRegularExpression tag_pattern(QStringLiteral("^v(\\d+\\.\\d+\\.\\d+)$"));
    QList<Release> releases;
    for (const auto& entry : document.array()) {
        const auto object = entry.toObject();
        const auto tag = object.value("tag_name").toString();
        const auto match = tag_pattern.match(tag);
        if (object.value("draft").toBool() || object.value("prerelease").toBool() || !match.hasMatch()) continue;
        Release release;
        release.version = QVersionNumber::fromString(match.captured(1));
        if (release.version.majorVersion() != major) continue;
        release.tag = tag;
        release.page = QUrl(object.value("html_url").toString());
        for (const auto& asset : object.value("assets").toArray()) {
            const auto file = asset.toObject();
            if (file.value("name").toString() == QStringLiteral("gbcr-%1.hex").arg(tag))
                release.hex = QUrl(file.value("browser_download_url").toString());
        }
        if (release.hex.isValid() && !release.hex.isEmpty()) releases.append(release);
    }
    std::sort(releases.begin(), releases.end(), [](const Release& a, const Release& b) { return a.version > b.version; });
    return releases;
}

QUrl releases_url() { return QUrl(QStringLiteral("https://api.github.com/repos/ifilot/gameboy-cartridge-reader/releases")); }

Job::Job(Request request, QObject* parent) : QThread(parent), request_(std::move(request)) {}

bool Job::request_bootloader()
{
    try {
        SerialInterface serial(request_.reader_port.toStdString(), request_.reader_baudrate, 1500);
        serial.open_port();
        try { serial.get_board_info(); }
        catch (const std::exception&) {} // The USB-only image is refused for cartridges, but knows BOOTLOAD.
        if (!serial.synchronized() || serial.firmware_version() < bootload_version) return false;
        serial.enter_bootloader();
        serial.close_port();
        qInfo().noquote() << "Asked the reader on" << request_.reader_port << "to restart into its bootloader";
        return true;
    } catch (const std::exception& error) {
        qInfo().noquote() << "Could not ask the reader to restart:" << error.what();
        return false;
    }
}

QString Job::wait_for_port(bool bootloader, int timeout_ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_ms && !isInterruptionRequested()) {
        for (const auto& port : QSerialPortInfo::availablePorts())
            if (port.vendorIdentifier() == reader_vid && port.productIdentifier() == reader_pid &&
                port.serialNumber().isEmpty() == bootloader)
                return port.portName();
        msleep(100);
    }
    return {};
}

void Job::flash(const QString& name)
{
    QSerialPort port(name);
    QElapsedTimer timer;
    timer.start();
    bool open = false;
    while (!(open = port.open(QIODevice::ReadWrite)) && timer.elapsed() < 3000) msleep(50); // the port may still be settling
    if (!open) fail(QStringLiteral("Cannot open the bootloader on %1: %2").arg(name, port.errorString()));
    port.setBaudRate(57600);
    port.setDataBits(QSerialPort::Data8);
    port.setParity(QSerialPort::NoParity);
    port.setStopBits(QSerialPort::OneStop);
    port.setFlowControl(QSerialPort::NoFlowControl);
    port.setDataTerminalReady(true);
    port.clear();

    auto send = [&](const QByteArray& bytes) {
        QElapsedTimer deadline;
        deadline.start();
        if (port.write(bytes) != bytes.size()) fail(QStringLiteral("Writing to the bootloader failed: %1").arg(port.errorString()));
        while (port.bytesToWrite())
            if (deadline.elapsed() > 3000 || !port.waitForBytesWritten(3000 - int(deadline.elapsed())))
                fail(QStringLiteral("Writing to the bootloader failed: %1").arg(port.errorString()));
    };
    auto receive = [&](qsizetype length, int timeout_ms) {
        QByteArray reply;
        QElapsedTimer deadline;
        deadline.start();
        while (reply.size() < length) {
            reply += port.read(length - reply.size());
            if (reply.size() == length) break;
            const int left = timeout_ms - int(deadline.elapsed());
            if (left <= 0 || !port.waitForReadyRead(left))
                fail(QStringLiteral("The bootloader stopped answering (%1 of %2 bytes).").arg(reply.size()).arg(length));
        }
        return reply;
    };
    auto ask = [&](const QByteArray& command, qsizetype length, int timeout_ms = 2000) {
        send(command);
        return receive(length, timeout_ms);
    };
    auto acknowledged = [&](const QByteArray& command, int timeout_ms = 2000) {
        if (ask(command, 1, timeout_ms) != "\r")
            fail(QStringLiteral("The bootloader refused command '%1'.").arg(QChar(command[0])));
    };

    // Identify before changing anything.
    const auto identity = ask("S", 7);
    if (identity != "CATERIN")
        fail(QStringLiteral("This is not the reader's Caterina bootloader (it reports '%1'). Nothing was changed.")
             .arg(QString::fromLatin1(identity)));
    const auto signature = ask("s", 3);
    if (signature != QByteArray::fromHex("87951e"))
        fail(QStringLiteral("The bootloader reports chip signature %1, not the reader's ATmega32U4. Nothing was changed.")
             .arg(QString::fromLatin1(signature.toHex(' '))));
    const auto block = ask("b", 3);
    const int page = (quint8(block[1]) << 8) | quint8(block[2]);
    if (block[0] != 'Y' || page < 2 || page > 1024 || page % 2)
        fail(QStringLiteral("The bootloader reports an unusable page size. Nothing was changed."));
    if (isInterruptionRequested()) throw Cancelled{};

    QByteArray data = request_.image.data;
    data.append(QByteArray((page - data.size() % page) % page, '\xff'));
    const int pages = int(data.size() / page);
    auto address = [&](int index) {
        const int word = index * page / 2;
        acknowledged(QByteArray("A") + char(word >> 8) + char(word & 0xff));
    };
    auto write_page = [&](int index) {
        const auto chunk = data.mid(index * page, page);
        if (index && chunk.count('\xff') == page) return; // erased already
        address(index);
        acknowledged(QByteArray("B") + char(page >> 8) + char(page & 0xff) + 'F' + chunk, 5000);
    };
    auto verify_page = [&](int index) {
        address(index);
        const auto got = ask(QByteArray("g") + char(page >> 8) + char(page & 0xff) + 'F', page, 5000);
        if (got != data.mid(index * page, page))
            fail(QStringLiteral("Verification failed at 0x%1. %2").arg(index * page, 4, 16, QLatin1Char('0'))
                 .arg(index ? tr("The new firmware was not started; the reader stays in its bootloader. Install again.")
                            : tr("Install again; if it fails again, press the reset button and install again.")));
    };

    // Page 0 (the reset vector) comes last: until it is written Caterina sees no
    // firmware, so it neither times out nor starts a half-written image.
    emit progress(0, 0, tr("Erasing the firmware"));
    acknowledged("e", 15000);
    for (int index = 1; index < pages; ++index) {
        write_page(index);
        emit progress(index, pages, tr("Writing firmware"));
    }
    for (int index = 1; index < pages; ++index) {
        verify_page(index);
        emit progress(index, pages, tr("Verifying firmware"));
    }
    write_page(0);
    verify_page(0);
    emit progress(pages, pages, tr("Verifying firmware"));
    acknowledged("E");
    port.close();
    qInfo().noquote() << "Firmware" << request_.image.version.toString() << "written and verified:" << data.size() << "bytes";
}

void Job::run()
{
    try {
        used_bootload_ = !request_.reader_port.isEmpty() && request_bootloader();
        QString port = request_.bootloader_port;
        if (!used_bootload_) emit reset_needed();
        if (port.isEmpty()) {
            emit progress(0, 0, used_bootload_ ? tr("Restarting the reader") : tr("Waiting for the reset button"));
            port = wait_for_port(true, used_bootload_ ? 10000 : request_.bootloader_wait_ms);
            if (port.isEmpty() && used_bootload_ && !isInterruptionRequested()) {
                emit reset_needed(); // it did not restart by itself
                emit progress(0, 0, tr("Waiting for the reset button"));
                port = wait_for_port(true, request_.bootloader_wait_ms);
            }
            if (isInterruptionRequested()) throw Cancelled{};
            if (port.isEmpty()) fail(tr("The reader's bootloader did not appear. Press the reset button on the reader, then install again."));
        }
        qInfo().noquote() << "Bootloader on" << port;
        flash(port);

        emit progress(0, 0, tr("Starting the new firmware"));
        const auto reader = request_.new_reader_port.isEmpty() ? wait_for_port(false, 15000) : request_.new_reader_port;
        for (int attempt = 0; !reader.isEmpty() && identity_.isEmpty() && attempt < 20; ++attempt) {
            SerialInterface serial(reader.toStdString(), request_.reader_baudrate, 1000);
            try {
                serial.open_port();
                identity_ = QString::fromStdString(serial.get_board_info());
            } catch (const std::exception&) {
                if (!serial.firmware_version().isNull()) // the USB-only image identifies, then is refused
                    identity_ = QStringLiteral("GBCR-AVR-V%1 (USB-only diagnostic)").arg(serial.firmware_version().toString());
                else msleep(250);
            }
        }
    } catch (const Cancelled&) {
        cancelled_ = true;
    } catch (const std::exception& exception) {
        error_ = QString::fromUtf8(exception.what());
        qWarning().noquote() << "Firmware update failed:" << error_;
    }
}

} // namespace firmware
