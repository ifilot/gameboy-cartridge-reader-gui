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

#include "cartridgejob.h"
#include "serial_interface.h"
#include <QDebug>
#include <QRegularExpression>
#include <stdexcept>
#include <utility>

namespace {
struct Cancelled {};

/** @brief cart.c's latest error as one line (its messages wrap for a terminal). */
QString cart_error() { return QString::fromUtf8(cf_error()).replace(QRegularExpression(QStringLiteral("\\s*\\n\\s*")), QStringLiteral(" ")); }

/** @brief Progress of one phase in 4 KiB blocks, fed by cart.c's poll hook. */
struct Progress {
    CartridgeJob* job;
    QString phase;
    int base = 0;   ///< Blocks before the current cart.c call.
    int span = 0;   ///< Blocks that the current call covers.
    int total = 0;  ///< Blocks in the whole phase.
};

/** @brief reader_t::poll: report progress; ask cart.c to stop when cancelled. */
int poll_progress(void* context, unsigned done, unsigned total)
{
    auto* progress = static_cast<Progress*>(context);
    emit progress->job->progress(progress->base + int(done * unsigned(progress->span) / (total ? total : 1)),
                                 progress->total, progress->phase);
    return progress->job->isInterruptionRequested() ? 1 : 0;
}
}

QString FlashCartridge::summary() const
{
    if (!found()) return {};
    return QStringLiteral("%1 · %2 · %3 KiB").arg(board == Board::Simple ? QStringLiteral("Simple") : QStringLiteral("ATF1502"),
                                                  chip).arg(banks * 16);
}

CartridgeJob::CartridgeJob(CartridgeRequest request, QObject* parent)
    : QThread(parent), request_(std::move(request)) {}

void CartridgeJob::check_cancelled()
{
    if (isInterruptionRequested()) throw Cancelled{};
}

void CartridgeJob::check(int rc)
{
    if (rc == 0) return;
    check_cancelled();
    throw std::runtime_error(cart_error().toStdString());
}

bool CartridgeJob::detect_flash(SerialInterface& serial, reader_t& reader, cart_t& cart)
{
    flash_ = {};
    if (reader_attach(&reader, serial.link(), "The reader", identity_.toLatin1().constData()) < 0 ||
        cart_detect(&reader, &cart) < 0) {
        if (!serial.synchronized()) throw std::runtime_error(cart_error().toStdString());
        flash_.note = cart_error();
        qInfo().noquote() << "No writable cartridge:" << flash_.note;
        return false;
    }
    flash_.board = cart.kind == CART_ATF1502 ? FlashCartridge::Board::Atf1502 : FlashCartridge::Board::Simple;
    flash_.chip = QString::fromLatin1(cart.chip);
    flash_.banks = cart.banks;
    qInfo().noquote() << "Writable cartridge:" << flash_.summary();
    return true;
}

void CartridgeJob::write_flash(SerialInterface& serial)
{
    reader_t reader;
    cart_t cart;
    const auto& rom = request_.payload;
    if (!detect_flash(serial, reader, cart))
        throw std::runtime_error(QStringLiteral("No writable cartridge found: %1").arg(flash_.note).toStdString());
    if (flash_.board != request_.flash.board || flash_.chip != request_.flash.chip)
        throw std::runtime_error(QStringLiteral("The inserted cartridge (%1) is not the one confirmed for writing (%2). "
            "Nothing was written.").arg(flash_.summary(), request_.flash.summary()).toStdString());
    const unsigned int count = unsigned((rom.size() + BANK_SIZE - 1) / BANK_SIZE);
    if (rom.isEmpty() || count > cart.banks)
        throw std::runtime_error(QStringLiteral("The ROM is %1 KiB; this cartridge holds %2 KiB. Nothing was written.")
            .arg((rom.size() + 1023) / 1024).arg(cart.banks * 16).toStdString());
    QByteArray image = rom;
    image.append(QByteArray(qsizetype(count * BANK_SIZE) - rom.size(), '\xff'));
    const auto* data = reinterpret_cast<const uint8_t*>(image.constData());
    const int blocks = int(count * BANK_SIZE / BLOCK_SIZE), per_bank = int(BANK_SIZE / BLOCK_SIZE);

    Progress progress{this, tr("Erasing cartridge"), 0, 8, 8};
    reader.poll = poll_progress;
    reader.poll_ctx = &progress;
    emit this->progress(0, 8, progress.phase);
    check(cart_erase(&reader, &cart));
    progress = {this, tr("Writing ROM"), 0, per_bank, blocks};
    for (unsigned int bank = 0; bank < count; ++bank, progress.base += per_bank)
        check(cart_program(&reader, &cart, bank, data + bank * BANK_SIZE));
    progress = {this, tr("Verifying ROM"), 0, per_bank, blocks};
    for (unsigned int bank = 0; bank < count; ++bank, progress.base += per_bank)
        check(cart_verify(&reader, &cart, bank, data + bank * BANK_SIZE, 1));
    emit this->progress(blocks, blocks, progress.phase);
    if (cart.kind == CART_ATF1502) check(cart_select(&reader, 1)); // Leave it as a cold start does.
}

void CartridgeJob::read_flash(SerialInterface& serial)
{
    reader_t reader;
    cart_t cart;
    if (!detect_flash(serial, reader, cart) || flash_.board != FlashCartridge::Board::Atf1502)
        throw std::runtime_error("The ATF1502 cartridge is no longer inserted. Read the header again.");
    if (request_.rom_banks < 2 || request_.rom_banks > cart.banks)
        throw std::runtime_error(QStringLiteral("The header declares %1 KiB, but this cartridge holds %2 KiB.")
            .arg(request_.rom_banks * 16).arg(cart.banks * 16).toStdString());
    const int per_bank = int(BANK_SIZE / BLOCK_SIZE);
    Progress progress{this, tr("Reading ROM"), 0, per_bank, int(request_.rom_banks) * per_bank};
    reader.poll = poll_progress;
    reader.poll_ctx = &progress;
    QByteArray bank_data(BANK_SIZE, '\0');
    for (unsigned int bank = 0; bank < request_.rom_banks; ++bank, progress.base += per_bank) {
        check(cart_read_bank(&reader, &cart, bank, reinterpret_cast<uint8_t*>(bank_data.data())));
        data_ += bank_data;
    }
    check(cart_select(&reader, 1));
}

void CartridgeJob::run()
{
    // Construct and destroy QSerialPort on this thread, including every failure path.
    SerialInterface serial(request_.port.toStdString(), request_.baudrate);
    bool ram_enabled = false;
    bool rom_banking_touched = false;
    try {
        check_cancelled();
        serial.open_port();
        identity_ = QString::fromStdString(serial.get_board_info());
        using Task = CartridgeRequest::Task;
        switch (request_.task) {
        case Task::Connect:
            build_time_ = QString::fromStdString(serial.get_compile_time());
            break;
        case Task::Header: {
            data_ = serial.read_header();
            reader_t reader;
            cart_t cart;
            detect_flash(serial, reader, cart); // Any cartridge; only flash commands on AUDIO.
            break;
        }
        case Task::DetectFlash: {
            reader_t reader;
            cart_t cart;
            detect_flash(serial, reader, cart);
            break;
        }
        case Task::BackupRom: {
            if (request_.flash.board == FlashCartridge::Board::Atf1502) {
                read_flash(serial);
                break;
            }
            if (request_.rom_banks < 2 || request_.rom_banks > 512)
                throw std::runtime_error("Invalid ROM bank count.");
            const unsigned int limit = request_.mapper == 0 ? 2 : request_.mapper == 2 ? 16 : request_.mapper == 5 ? 512 : 128;
            if (request_.rom_banks > limit) throw std::runtime_error("ROM size exceeds this mapper's supported bank range.");
            rom_banking_touched = true;
            const int total = int(request_.rom_banks * 4);
            for (unsigned int bank = 0; bank < request_.rom_banks; ++bank) {
                check_cancelled();
                serial.change_rom_bank(bank, request_.mapper);
                // Standard MBC1 maps banks 20/40/60 into the lower window in mode 1.
                const unsigned int base = bank == 0 || (request_.mapper == 1 && !(bank & 0x1f)) ? 0 : 4;
                for (unsigned int sector = 0; sector < 4; ++sector) {
                    check_cancelled();
                    data_ += serial.read_sector(base + sector);
                    emit progress(int(bank * 4 + sector + 1), total, tr("Reading ROM"));
                }
            }
            break;
        }
        case Task::BackupSave:
        case Task::RestoreSave: {
            const bool writing = request_.task == Task::RestoreSave;
            const unsigned int size = request_.ram_kib * 1024;
            if (!size || size > 131072 || !request_.ram_banks || request_.ram_banks > 16 ||
                (writing && request_.payload.size() != size))
                throw std::runtime_error("Invalid save-memory size or payload.");
            serial.prepare_ram(request_.mapper);
            rom_banking_touched = request_.mapper == 1;
            const unsigned int chunks = (size + 4095) / 4096;
            for (unsigned int chunk = 0; chunk < chunks; ++chunk) {
                check_cancelled();
                if (!(chunk & 1)) {
                    if (ram_enabled) serial.set_ram(false);
                    ram_enabled = false;
                    serial.change_ram_bank(chunk / 2);
                    serial.set_ram(true);
                    ram_enabled = true;
                }
                const unsigned int length = qMin(4096u, size - chunk * 4096);
                if (writing) {
                    const auto expected = request_.payload.mid(chunk * 4096, length);
                    serial.write_ram(expected, chunk & 1);
                    if (serial.read_sector(0x0a + (chunk & 1)).first(length) != expected)
                        throw std::runtime_error("Save restore verification failed. The cartridge save may be incomplete.");
                } else data_ += serial.read_sector(0x0a + (chunk & 1)).first(length);
                emit progress(int(chunk + 1), int(chunks), writing ? tr("Restoring and verifying save") : tr("Reading save"));
            }
            serial.set_ram(false);
            ram_enabled = false;
            break;
        }
        case Task::FlashRom:
            write_flash(serial);
            break;
        }
        check_cancelled();
    } catch (const Cancelled&) {
        cancelled_ = true;
        data_.clear();
        qInfo() << "Operation cancelled at a block boundary";
    } catch (const std::exception& exception) {
        error_ = QString::fromUtf8(exception.what());
        data_.clear();
        qWarning().noquote() << "Reader operation failed:" << error_;
    }
    if (ram_enabled && serial.synchronized()) {
        try { serial.set_ram(false); }
        catch (const std::exception& exception) { qWarning() << "Could not disable RAM:" << exception.what(); }
    }
    if (rom_banking_touched && serial.synchronized()) {
        try { serial.change_rom_bank(0, request_.mapper); }
        catch (const std::exception& exception) { qWarning() << "Could not restore the ROM window:" << exception.what(); }
    }
    serial.close_port();
}
