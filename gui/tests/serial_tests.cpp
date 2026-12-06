#include <QtTest>
#include "serial_interface.h"
#include "cartridgejob.h"
#include "mainwindow.h"
#include "applicationlog.h"
#include "fake_reader.h"
#include "firmwareupdate.h"
#include "firmware_fixture.h"
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QFile>
#include <pty.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>

// A PTY exercises the real QSerialPort transport without a cartridge or mocked serial API.
class Firmware {
public:
    int master = -1, slave = -1;
    QString name;
    std::atomic<bool> stop{false};
    std::atomic<bool> bad_echo{false}, short_header{false}, diagnostic{false};
    std::atomic<int> status{0}, delay_ms{0};
    std::thread thread;
    std::mutex mutex;
    QList<QByteArray> commands;
    QByteArray memory = QByteArray(65536, '\xff');
    QByteArray version = "GBCR-AVR-V3.0.0";
    std::function<void(const QByteArray&)> observer;
    explicit Firmware(const QByteArray& identity = {}) {
        if (!identity.isEmpty()) version = identity;
        char path[128];
        if (openpty(&master, &slave, path, nullptr, nullptr)) qFatal("openpty failed");
        name = QString::fromLocal8Bit(path);
        thread = std::thread([this] { serve(); });
    }
    ~Firmware() {
        stop = true;
        if (thread.joinable()) thread.join();
        close(master); close(slave);
    }
    QList<QByteArray> captured() { std::lock_guard lock(mutex); return commands; }
    void send(const QByteArray& bytes) {
        // Fragment frames, including echoes, to exercise exact-length reads.
        for (qsizetype i = 0; i < bytes.size() && !stop; i += 17) {
            const auto part = bytes.mid(i, 17);
            qsizetype offset = 0;
            while (offset < part.size() && !stop) {
                const auto count = ::write(master, part.constData() + offset, size_t(part.size() - offset));
                if (count <= 0) return;
                offset += count;
            }
        }
    }
    void serve() {
        QByteArray input;
        QByteArray pending;
        int remaining = 0;
        while (!stop) {
            pollfd descriptor{master, POLLIN, 0};
            if (::poll(&descriptor, 1, 20) <= 0) continue;
            char block[8192];
            const auto length = ::read(master, block, sizeof(block));
            if (length <= 0) continue;
            input.append(block, length);
            while (!stop) {
                if (remaining) {
                    if (input.size() < remaining) break;
                    const auto data = input.first(remaining);
                    input.remove(0, remaining);
                    if (pending.startsWith("WRST")) {
                        const int address = pending.mid(4).toInt(nullptr, 16);
                        memory.replace(address, remaining, data);
                    } else {
                        const int address = pending == "RMWR4kB0" ? 0xb000 : 0xa000;
                        memory.replace(address, remaining, data);
                    }
                    remaining = 0;
                }
                if (input.size() < 8) break;
                const auto command = input.first(8);
                input.remove(0, 8);
                { std::lock_guard lock(mutex); commands.append(command); }
                if (observer) observer(command);
                if (delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms.load()));
                send(bad_echo ? QByteArray("BADECHO!") : command);
                if (bad_echo) continue;
                if (command == "READINFO") send(version.leftJustified(16, '\0'));
                else if (command == "COMPTIME") send(QByteArray("Nov  4 2026\0\0\0\0\0", 16) + QByteArray("21:30:00\0\0\0\0\0\0\0\0", 16));
                else if (command == "STATUS00") { QByteArray reply; reply.append(char(status.load())); reply.append(char(diagnostic.load())); send(reply); }
                else if (command == "READHDR0") send(memory.first(short_header ? 32 : 0x150));
                else if (command == "DEVIDSST") send(QByteArray::fromHex("bfb5"));
                else if (command.startsWith("RDBK")) send(memory.mid(command.mid(4).toInt(nullptr, 16), 4096));
                else if (command.startsWith("ESST")) {
                    memory.replace(command.mid(4).toInt(nullptr, 16), 4096, QByteArray(4096, '\xff'));
                    send(QByteArray::fromHex("0001"));
                } else if (command.startsWith("WRST")) { pending = command; remaining = 256; }
                else if (command.startsWith("RMWR")) { pending = command; remaining = command == "RMWR2k00" ? 2048 : 4096; }
            }
        }
    }
};

// cartflash's simulated reader with a writable cartridge (cli/tests/fake_reader.c) behind a PTY:
// the same firmware, CPLD and flash model that the command line is tested against.
class FakeCartridge {
public:
    int master = -1, slave = -1;
    QString name;
    fake_t* fake;
    std::atomic<bool> stop{false};
    std::thread thread;
    FakeCartridge(const char* version, uint8_t device_id, bool simple) {
        fake = static_cast<fake_t*>(std::calloc(1, sizeof(fake_t))); // fake_init frees its reply buffer
        fake_init(fake, version, device_id);
        fake->simple = simple;
        char path[128];
        if (openpty(&master, &slave, path, nullptr, nullptr)) qFatal("openpty failed");
        name = QString::fromLocal8Bit(path);
        thread = std::thread([this] { serve(); });
    }
    ~FakeCartridge() {
        stop = true;
        if (thread.joinable()) thread.join();
        close(master); close(slave);
        std::free(fake->out);
        std::free(fake);
    }
    void serve() {
        while (!stop) {
            pollfd descriptor{master, POLLIN, 0};
            if (::poll(&descriptor, 1, 20) <= 0) continue;
            uint8_t block[8192];
            const auto length = ::read(master, block, sizeof(block));
            if (length <= 0) continue;
            fake_receive(fake, block, size_t(length));
            while (fake->out_pos < fake->out_len && !stop) {
                const auto count = ::write(master, fake->out + fake->out_pos, fake->out_len - fake->out_pos);
                if (count > 0) fake->out_pos += size_t(count);
            }
            fake->out_pos = fake->out_len = 0;
        }
    }
    /** A ROM whose banks all differ, like the CARTTEST image. */
    static QByteArray rom(int banks) {
        QByteArray data(banks * 16384, '\0');
        for (int i = 0; i < data.size(); ++i) data[i] = char(i ^ (i >> 8) ^ ((i >> 14) * 0x1d));
        return data;
    }
    QByteArray flash(int bytes) const { return QByteArray(reinterpret_cast<const char*>(fake->flash), bytes); }
};

// The reader's Caterina bootloader (AVR109 over USB CDC) behind a PTY, with 28 KiB of
// application flash that, like real flash, only clears bits until it is erased.
class FakeCaterina {
public:
    int master = -1, slave = -1;
    QString name;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::mutex mutex;
    QByteArray flash = QByteArray(firmware::application_size, '\0'); // old firmware, not erased
    QByteArray signature = QByteArray::fromHex("87951e");
    QByteArray commands;      // every command letter, in order
    QList<int> written;       // pages written, in order
    int corrupt_page = -1;    // reads back wrong
    bool exited = false;
    FakeCaterina() {
        char path[128];
        if (openpty(&master, &slave, path, nullptr, nullptr)) qFatal("openpty failed");
        name = QString::fromLocal8Bit(path);
        thread = std::thread([this] { serve(); });
    }
    ~FakeCaterina() {
        stop = true;
        if (thread.joinable()) thread.join();
        close(master); close(slave);
    }
    void send(const QByteArray& bytes) {
        for (qsizetype offset = 0; offset < bytes.size() && !stop;) {
            const auto count = ::write(master, bytes.constData() + offset, size_t(bytes.size() - offset));
            if (count > 0) offset += count;
        }
    }
    /** @brief Handle one complete command at the front of input; false if more bytes are needed. */
    bool handle(QByteArray& input, int& address) {
        const char command = input[0];
        auto take = [&](qsizetype length) { input.remove(0, length); };
        switch (command) {
        case 'S': take(1); send("CATERIN"); break;
        case 's': take(1); send(signature); break;
        case 'b': take(1); send(QByteArray::fromHex("590080")); break;
        case 'e': take(1); flash.fill('\xff'); send("\r"); break;
        case 'E': take(1); exited = true; send("\r"); break;
        case 'A':
            if (input.size() < 3) return false;
            address = ((quint8(input[1]) << 8) | quint8(input[2])) * 2;
            take(3); send("\r"); break;
        case 'B': case 'g': {
            if (input.size() < 4) return false;
            const int length = (quint8(input[1]) << 8) | quint8(input[2]);
            if (input[3] != 'F') { take(4); send("?"); break; }
            if (command == 'g') {
                auto data = flash.mid(address, length);
                if (address / 128 == corrupt_page) data[5] = char(~data[5]);
                take(4); address += length; send(data); break;
            }
            if (input.size() < 4 + length) return false;
            for (int i = 0; i < length; ++i) flash[address + i] = char(flash[address + i] & input[4 + i]);
            written.append(address / 128);
            take(4 + length); address += length; send("\r"); break;
        }
        default: take(1); send("?"); break; // includes 'l': lock bits must never be written
        }
        commands.append(command);
        return true;
    }
    void serve() {
        QByteArray input;
        int address = 0;
        while (!stop) {
            pollfd descriptor{master, POLLIN, 0};
            if (::poll(&descriptor, 1, 20) <= 0) continue;
            char block[4096];
            const auto length = ::read(master, block, sizeof(block));
            if (length <= 0) continue;
            input.append(block, length);
            std::lock_guard lock(mutex);
            while (!input.isEmpty() && handle(input, address)) {}
        }
    }
};

/** @brief A firmware update that skips the USB search: these ports stand in for the reader. */
firmware::Request firmware_request(const QByteArray& image, const QString& reader, const QString& bootloader, const QString& restarted)
{
    firmware::Request request;
    request.image = firmware::parse_hex(intel_hex(image));
    request.reader_port = reader;
    request.bootloader_port = bootloader;
    request.new_reader_port = restarted;
    return request;
}

/** @brief The request for writing rom to the cartridge the user confirmed. */
CartridgeRequest flash_request(const QString& port, const QByteArray& rom, FlashCartridge::Board board, const QString& chip, unsigned banks)
{
    CartridgeRequest request;
    request.port = port;
    request.task = CartridgeRequest::Task::FlashRom;
    request.payload = rom;
    request.flash.board = board;
    request.flash.chip = chip;
    request.flash.banks = banks;
    return request;
}

class SerialTests : public QObject {
    Q_OBJECT
private slots:
    void connection_and_header_drive_action_state() {
        Firmware device;
        QFile fixture(":/assets/roms/flappybird.gb");
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        device.memory = fixture.readAll().leftJustified(65536, '\0');
        device.memory.replace(0x134, 16, QByteArray("TEST CART").leftJustified(16, '\0'));
        uint8_t checksum = 0;
        for (int i = 0x134; i <= 0x14c; ++i) checksum -= uint8_t(device.memory[i]) + 1;
        device.memory[0x14d] = char(checksum);
        ApplicationLog log;
        MainWindow window(log);
        auto* ports = window.findChild<QComboBox*>("serialPorts");
        ports->addItem("Simulated GBCR", device.name);
        ports->setItemData(ports->count() - 1, 115200, Qt::UserRole + 1);
        ports->setCurrentIndex(ports->count() - 1);
        auto* connect_button = window.findChild<QPushButton*>("connectReader");
        connect_button->click();
        QTRY_COMPARE(connect_button->text(), QString("Disconnect"));
        auto* backup = window.findChild<QPushButton*>("backupRom");
        QVERIFY(!backup->isEnabled());
        window.findChild<QPushButton*>("readHeader")->click();
        QTRY_VERIFY(backup->isEnabled());
        QCOMPARE(window.findChild<QLabel*>("cartridgeField0")->text(), QString("TEST CART"));
        QVERIFY(!window.findChild<QPushButton*>("backupSave")->isEnabled());
        QCOMPARE(window.findChild<QLabel*>("cartridgeField6")->text(), QString("Valid"));
        QCOMPARE(window.findChild<QLabel*>("cartridgeField7")->text(), QString("Valid"));
        // This reader always answers the flash ID and ignores the bank register: the simple board.
        QCOMPARE(window.findChild<QLabel*>("flashCartridge")->text(), QString::fromUtf8("Simple · SST39SF010 · 32 KiB"));
        if (qEnvironmentVariableIsSet("GBCR_CAPTURE_DIR"))
            window.grab().save(qEnvironmentVariable("GBCR_CAPTURE_DIR") + "/connected.png");
        connect_button->click();
        QVERIFY(!backup->isEnabled());
        QCOMPARE(window.findChild<QLabel*>("cartridgeField0")->text(), QString::fromUtf8("—"));
        QCOMPARE(window.findChild<QLabel*>("flashCartridge")->text(), QString("Cartridge not detected yet"));
    }
    void fragmented_frames_are_reassembled() {
        Firmware device;
        SerialInterface serial(device.name.toStdString(), 115200, 500);
        serial.open_port();
        QCOMPARE(serial.get_board_info(), std::string("GBCR-AVR-V3.0.0"));
        QCOMPARE(serial.get_compile_time(), std::string("Nov  4 2026 21:30:00"));
        QCOMPARE(serial.read_header().size(), 336);
        QCOMPARE(serial.read_sector(15).size(), 4096);
        QVERIFY_EXCEPTION_THROWN(serial.read_sector(16), std::runtime_error);
    }
    void bad_echo_is_not_retried() {
        Firmware device;
        device.bad_echo = true;
        SerialInterface serial(device.name.toStdString(), 115200, 150);
        serial.open_port();
        QVERIFY_EXCEPTION_THROWN(serial.get_board_info(), std::runtime_error);
        QCOMPARE(device.captured().size(), 1);
    }
    void incomplete_response_has_a_deadline() {
        Firmware device;
        device.short_header = true;
        SerialInterface serial(device.name.toStdString(), 115200, 150);
        serial.open_port();
        QElapsedTimer elapsed; elapsed.start();
        QVERIFY_EXCEPTION_THROWN(serial.read_header(), std::runtime_error);
        QVERIFY(elapsed.elapsed() < 1000);
    }
    void diagnostic_firmware_is_rejected() {
        Firmware device;
        device.diagnostic = true;
        SerialInterface serial(device.name.toStdString(), 115200, 500);
        serial.open_port();
        QVERIFY_EXCEPTION_THROWN(serial.get_board_info(), std::runtime_error);
    }
    void mapper_registers_keep_high_bank_bits() {
        Firmware device;
        SerialInterface serial(device.name.toStdString(), 115200, 500);
        serial.open_port();
        serial.change_rom_bank(0x100, 5);
        auto commands = device.captured();
        QCOMPARE(commands[0], QByteArray("WR210000"));
        QCOMPARE(commands[1], QByteArray("WR300001"));
        serial.change_rom_bank(0x20, 1);
        commands = device.captured();
        QCOMPARE(commands[2], QByteArray("WR600001"));
        QCOMPARE(commands[3], QByteArray("WR400001"));
        QCOMPARE(commands[4], QByteArray("WR210001"));
    }
    void header_detects_both_writable_cartridges() {
        using Board = FlashCartridge::Board;
        struct Case { bool simple; uint8_t id; Board board; unsigned banks; const char* summary; };
        const Case cases[] = {
            { true, 0xb5, Board::Simple, 2, "Simple · SST39SF010 · 32 KiB" },
            { true, 0xb7, Board::Simple, 2, "Simple · SST39SF040 · 32 KiB" },
            { false, 0xb5, Board::Atf1502, 8, "ATF1502 · SST39SF010 · 128 KiB" },
            { false, 0xb7, Board::Atf1502, 32, "ATF1502 · SST39SF040 · 512 KiB" },
        };
        for (const auto& c : cases) {
            FakeCartridge device("GBCR-AVR-V3.1.0", c.id, c.simple);
            device.fake->bank = 2; // An even bank: the flash ID only answers after selecting bank 1.
            CartridgeRequest request;
            request.port = device.name;
            request.task = CartridgeRequest::Task::Header;
            CartridgeJob job(request);
            job.start(); QVERIFY(job.wait(10000));
            QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
            QCOMPARE(job.data().size(), 0x150);
            QCOMPARE(job.flash().board, c.board);
            QCOMPARE(job.flash().banks, c.banks);
            QCOMPARE(job.flash().summary(), QString::fromUtf8(c.summary));
            if (!c.simple) QCOMPARE(device.fake->bank, uint8_t(1));
        }
    }
    void header_of_a_game_is_not_a_writable_cartridge() {
        FakeCartridge device("GBCR-AVR-V3.1.0", 0xb5, false);
        device.fake->mask_rom = true;
        CartridgeRequest request;
        request.port = device.name;
        request.task = CartridgeRequest::Task::Header;
        CartridgeJob job(request);
        job.start(); QVERIFY(job.wait(10000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QCOMPARE(job.data().size(), 0x150);
        QVERIFY(!job.flash().found());
        QVERIFY(job.flash().note.contains("no flash chip answers"));
    }
    void simple_cartridge_is_written_with_sector_erase() {
        FakeCartridge device("GBCR-AVR-V3.1.0", 0xb5, true);
        const auto rom = FakeCartridge::rom(2);
        CartridgeJob job(flash_request(device.name, rom, FlashCartridge::Board::Simple, "SST39SF010", 2));
        job.start(); QVERIFY(job.wait(20000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QCOMPARE(device.flash(32768), rom);
        QCOMPARE(device.fake->esst_commands, 8u);
        QCOMPARE(device.fake->wb_commands, 0u);
    }
    void atf1502_cartridge_is_written_bank_by_bank() {
        FakeCartridge device("GBCR-AVR-V3.1.0", 0xb5, false);
        device.fake->bank = 4;
        auto rom = FakeCartridge::rom(8).first(7 * 16384 + 1000); // padded with 0xFF to whole banks
        CartridgeJob job(flash_request(device.name, rom, FlashCartridge::Board::Atf1502, "SST39SF010", 8));
        QList<int> totals;
        connect(&job, &CartridgeJob::progress, &job, [&](int, int total, const QString&) { totals.append(total); }, Qt::DirectConnection);
        job.start(); QVERIFY(job.wait(30000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QCOMPARE(device.flash(rom.size()), rom);
        QCOMPARE(device.flash(8 * 16384).mid(rom.size()), QByteArray(8 * 16384 - rom.size(), '\xff'));
        QVERIFY(device.fake->wb_commands > 0);  // even banks with WB (firmware 3.1)
        QCOMPARE(device.fake->esst_commands, 0u);
        QCOMPARE(device.fake->bank, uint8_t(1));
        QVERIFY(totals.contains(32));           // 8 banks of four 4 KiB blocks
    }
    void atf1502_backup_uses_its_bank_register() {
        FakeCartridge device("GBCR-AVR-V3.1.0", 0xb6, false);
        CartridgeRequest request;
        request.port = device.name;
        request.task = CartridgeRequest::Task::BackupRom;
        request.mapper = 3; // whatever the header says
        request.rom_banks = 16;
        request.flash.board = FlashCartridge::Board::Atf1502;
        CartridgeJob job(request);
        job.start(); QVERIFY(job.wait(20000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QCOMPARE(job.data(), device.flash(16 * 16384));
    }
    void writing_refuses_a_different_or_too_small_cartridge() {
        {   // Confirmed as the ATF1502 cartridge, but the simple one is inserted now.
            FakeCartridge device("GBCR-AVR-V3.1.0", 0xb5, true);
            CartridgeJob job(flash_request(device.name, FakeCartridge::rom(2), FlashCartridge::Board::Atf1502, "SST39SF010", 8));
            job.start(); QVERIFY(job.wait(10000));
            QVERIFY(job.error().contains("not the one confirmed"));
            QCOMPARE(device.fake->esst_commands + device.fake->wb_commands + device.fake->wrst_commands, 0u);
        }
        {   // 64 KiB on the simple cartridge.
            FakeCartridge device("GBCR-AVR-V3.1.0", 0xb5, true);
            CartridgeJob job(flash_request(device.name, FakeCartridge::rom(4), FlashCartridge::Board::Simple, "SST39SF010", 2));
            job.start(); QVERIFY(job.wait(10000));
            QVERIFY(job.error().contains("this cartridge holds 32 KiB"));
            QCOMPARE(device.fake->esst_commands, 0u);
        }
    }
    void flash_write_can_be_cancelled() {
        FakeCartridge device("GBCR-AVR-V3.1.0", 0xb7, false);
        CartridgeJob job(flash_request(device.name, FakeCartridge::rom(8), FlashCartridge::Board::Atf1502, "SST39SF040", 32));
        connect(&job, &CartridgeJob::progress, &job, [&](int, int, const QString& phase) {
            if (phase == "Writing ROM") job.requestInterruption();
        }, Qt::DirectConnection);
        job.start(); QVERIFY(job.wait(10000));
        QVERIFY(job.cancelled());
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
    }
    void firmware_update_restarts_a_reader_with_bootload() {
        Firmware reader("GBCR-AVR-V3.2.0"), restarted("GBCR-AVR-V3.3.0");
        FakeCaterina bootloader;
        const auto image = firmware_image("3.3.0");
        firmware::Job job(firmware_request(image, reader.name, bootloader.name, restarted.name));
        std::atomic<int> resets{0};
        connect(&job, &firmware::Job::reset_needed, &job, [&] { ++resets; }, Qt::DirectConnection);
        job.start(); QVERIFY(job.wait(20000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QVERIFY(job.used_bootload());
        QCOMPARE(resets.load(), 0);
        QVERIFY(reader.captured().contains("BOOTLOAD"));
        QCOMPARE(job.identity(), QString("GBCR-AVR-V3.3.0"));
        std::lock_guard lock(bootloader.mutex);
        QCOMPARE(bootloader.flash.first(image.size()), image);
        QCOMPARE(bootloader.flash.mid(image.size()), QByteArray(firmware::application_size - image.size(), '\xff'));
        QVERIFY(bootloader.commands.startsWith("Ssbe"));  // identified before erasing
        QVERIFY(bootloader.commands.endsWith("E"));
        QVERIFY(!bootloader.commands.contains('l'));
        QVERIFY(bootloader.exited);
        // Page 0 (the reset vector) last; the two blank pages are not written.
        const int pages = (image.size() + 127) / 128;
        QCOMPARE(bootloader.written.size(), pages - 2);
        QCOMPARE(bootloader.written.last(), 0);
        QVERIFY(!bootloader.written.contains(32) && !bootloader.written.contains(33));
    }
    void firmware_update_of_an_older_reader_asks_for_the_reset_button() {
        Firmware reader("GBCR-AVR-V3.1.0"), restarted("GBCR-AVR-V3.2.0");
        FakeCaterina bootloader;
        const auto image = firmware_image("3.2.0", 0x280);
        firmware::Job job(firmware_request(image, reader.name, bootloader.name, restarted.name));
        std::atomic<int> resets{0};
        connect(&job, &firmware::Job::reset_needed, &job, [&] { ++resets; }, Qt::DirectConnection);
        job.start(); QVERIFY(job.wait(20000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QVERIFY(!job.used_bootload());
        QCOMPARE(resets.load(), 1);
        QVERIFY(!reader.captured().contains("BOOTLOAD"));
        QCOMPARE(job.identity(), QString("GBCR-AVR-V3.2.0"));
        std::lock_guard lock(bootloader.mutex);
        QCOMPARE(bootloader.flash.first(image.size()), image);
        QCOMPARE(bootloader.written, QList<int>({1, 2, 3, 4, 0}));
    }
    void firmware_update_refuses_another_chip() {
        FakeCaterina bootloader;
        bootloader.signature = QByteArray::fromHex("87941e"); // ATmega16U4
        firmware::Job job(firmware_request(firmware_image("3.2.0"), {}, bootloader.name, {}));
        job.start(); QVERIFY(job.wait(10000));
        QVERIFY(job.error().contains("not the reader's ATmega32U4"));
        QVERIFY(job.error().contains("Nothing was changed"));
        std::lock_guard lock(bootloader.mutex);
        QCOMPARE(bootloader.commands, QByteArray("Ss"));
        QCOMPARE(bootloader.flash, QByteArray(firmware::application_size, '\0'));
    }
    void firmware_verify_failure_keeps_the_reader_in_its_bootloader() {
        Firmware restarted("GBCR-AVR-V3.2.0");
        FakeCaterina bootloader;
        bootloader.corrupt_page = 7;
        firmware::Job job(firmware_request(firmware_image("3.2.0"), {}, bootloader.name, restarted.name));
        job.start(); QVERIFY(job.wait(20000));
        QVERIFY(job.error().contains("Verification failed at 0x0380"));
        QVERIFY(job.error().contains("stays in its bootloader"));
        QVERIFY(job.identity().isEmpty());
        std::lock_guard lock(bootloader.mutex);
        QVERIFY(!bootloader.written.contains(0));             // no reset vector: Caterina stays
        QCOMPARE(bootloader.flash.first(2), QByteArray("\xff\xff"));
        QVERIFY(!bootloader.exited);
    }
    void firmware_update_can_be_cancelled_while_waiting_for_the_reset_button() {
        firmware::Request request;
        request.image = firmware::parse_hex(intel_hex(firmware_image("3.2.0")));
        request.bootloader_wait_ms = 20000;
        firmware::Job job(request);
        connect(&job, &firmware::Job::reset_needed, &job, [&] { job.requestInterruption(); }, Qt::DirectConnection);
        QElapsedTimer elapsed; elapsed.start();
        job.start(); QVERIFY(job.wait(5000));
        QVERIFY(job.cancelled());
        QVERIFY(job.error().isEmpty());
        QVERIFY(elapsed.elapsed() < 2000);
    }
    void save_restore_reads_back_and_disables_ram() {
        Firmware device;
        CartridgeRequest request;
        request.port = device.name;
        request.task = CartridgeRequest::Task::RestoreSave;
        request.ram_kib = 8; request.ram_banks = 1;
        request.payload = QByteArray(8192, '\x5a');
        CartridgeJob job(request);
        job.start(); QVERIFY(job.wait(10000));
        QVERIFY2(job.error().isEmpty(), qPrintable(job.error()));
        QCOMPARE(device.memory.mid(0xa000, 8192), request.payload);
        const auto commands = device.captured();
        QVERIFY(commands.contains("RDBKa000"));
        QVERIFY(commands.contains("RDBKb000"));
        QCOMPARE(commands.last(), QByteArray("RAMOFF00"));
    }
    void restore_verification_failure_stops_and_disables_ram() {
        Firmware device;
        device.observer = [&](const QByteArray& command) { if (command == "RDBKa000") device.memory[0xa000] = 0; };
        CartridgeRequest request;
        request.port = device.name;
        request.task = CartridgeRequest::Task::RestoreSave;
        request.ram_kib = 8; request.ram_banks = 1;
        request.payload = QByteArray(8192, '\x5a');
        CartridgeJob job(request);
        job.start(); QVERIFY(job.wait(5000));
        QVERIFY(!job.error().isEmpty());
        const auto commands = device.captured();
        QVERIFY(!commands.contains("RMWR4kB0"));
        QCOMPARE(commands.last(), QByteArray("RAMOFF00"));
    }
    void cancellation_closes_at_a_block_boundary() {
        Firmware device;
        CartridgeRequest request;
        request.port = device.name;
        request.task = CartridgeRequest::Task::BackupRom;
        CartridgeJob job(request);
        device.observer = [&](const QByteArray& command) { if (command.startsWith("RDBK")) job.requestInterruption(); };
        job.start(); QVERIFY(job.wait(5000));
        QVERIFY(job.cancelled());
        QVERIFY(job.data().isEmpty());
        QVERIFY(job.error().isEmpty());
    }
};
QTEST_MAIN(SerialTests)
#include "serial_tests.moc"
