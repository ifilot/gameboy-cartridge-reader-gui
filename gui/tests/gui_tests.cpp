#include <QtTest>
#include "applicationlog.h"
#include "mainwindow.h"
#include "logwindow.h"
#include "gameboycamera.h"
#include "gameboydata.h"
#include "cartridgejob.h"
#include "firmwaredialog.h"
#include "firmwareupdate.h"
#include "firmware_fixture.h"
#include <QAction>
#include <QMessageBox>
#include <QProgressBar>
#include <QTemporaryDir>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <thread>

class GuiTests : public QObject {
    Q_OBJECT
private slots:
    void logging_is_bounded_and_thread_safe() {
        ApplicationLog log;
        std::thread a([&] { for (int i = 0; i < 3000; ++i) log.append(QtInfoMsg, QString::fromUtf8("Cartridge 🎮 %1").arg(i)); });
        std::thread b([&] { for (int i = 0; i < 3000; ++i) log.append(QtWarningMsg, QString::number(i)); });
        a.join(); b.join();
        QCOMPARE(log.snapshot().size(), 5000);
        const auto text = ApplicationLog::format({QDateTime::currentDateTime(), QtInfoMsg, "message %1 %2"});
        QVERIFY(text.endsWith("message %1 %2"));
        log.clear(); QCOMPARE(log.snapshot().size(), 0);
    }
    void log_filters_and_clear() {
        ApplicationLog log;
        log.append(QtDebugMsg, "debug detail");
        log.append(QtWarningMsg, QString::fromUtf8("USB café"));
        LogWindow window(log);
        window.show();
        log.append(QtInfoMsg, "Opened COM5 at 115200 baud");
        if (qEnvironmentVariableIsSet("GBCR_CAPTURE_DIR")) {
            window.show();
            window.grab().save(qEnvironmentVariable("GBCR_CAPTURE_DIR") + "/debug-log.png");
        }
        auto* text = window.findChild<QPlainTextEdit*>("logText");
        QVERIFY(text->toPlainText().contains("debug detail"));
        window.findChild<QComboBox*>("logSeverity")->setCurrentIndex(2);
        QVERIFY(!text->toPlainText().contains("debug detail"));
        QVERIFY(text->toPlainText().contains(QString::fromUtf8("USB café")));
        window.findChild<QLineEdit*>("logSearch")->setText("not found");
        QVERIFY(text->toPlainText().isEmpty());
        window.findChild<QLineEdit*>("logSearch")->clear();
        log.clear();
        QTRY_VERIFY(text->toPlainText().isEmpty());
    }
    void disconnected_actions_and_about() {
        ApplicationLog log;
        MainWindow window(log);
        window.show();
        if (qEnvironmentVariableIsSet("GBCR_CAPTURE_DIR")) {
            QDir().mkpath(qEnvironmentVariable("GBCR_CAPTURE_DIR"));
            window.grab().save(qEnvironmentVariable("GBCR_CAPTURE_DIR") + "/main.png");
        }
        QVERIFY(!window.findChild<QPushButton*>("backupRom")->isEnabled());
        QVERIFY(!window.findChild<QPushButton*>("restoreSave")->isEnabled());
        QVERIFY(window.findChild<QPushButton*>("flashRom")->isVisible());
        QVERIFY(!window.findChild<QPushButton*>("flashRom")->isEnabled());
        QVERIFY(!window.findChild<QPushButton*>("cancelOperation")->isEnabled());
        QTimer::singleShot(100, &window, [&] {
            auto* about = window.findChild<QDialog*>("aboutDialog");
            QVERIFY(about);
            QVERIFY(about->findChild<QLabel*>("aboutDiagnostics")->text().contains("Qt 6."));
            if (qEnvironmentVariableIsSet("GBCR_CAPTURE_DIR"))
                about->grab().save(qEnvironmentVariable("GBCR_CAPTURE_DIR") + "/about.png");
            about->reject();
        });
        window.findChild<QAction*>("aboutAction")->trigger();
        QVERIFY(window.findChild<QAction*>("firmwareAction")->isEnabled());
    }
    void firmware_hex_is_checked_before_use() {
        const auto image = firmware_image("3.2.0");
        auto parsed = firmware::parse_hex(intel_hex(image));
        QCOMPARE(parsed.data, image);
        QCOMPARE(parsed.version, QVersionNumber(3, 2, 0));
        // Windows line ends, an extended address of 0 and a start address are accepted; gaps read as erased.
        QByteArray text = hex_record(4, 0, QByteArray::fromHex("0000"));
        text += intel_hex(image.first(0x400), false) + hex_record(0, 0x800, "\x01\x02") + hex_record(3, 0, QByteArray(4, '\0'));
        text += hex_record(1, 0, {});
        text.replace("\n", "\r\n");
        parsed = firmware::parse_hex(text);
        QCOMPARE(parsed.data.size(), 0x802);
        QCOMPARE(parsed.data.mid(0x400, 0x400), QByteArray(0x400, '\xff'));
        QCOMPARE(parsed.data.mid(0x800), QByteArray("\x01\x02"));

        auto refused = [](const QByteArray& hex, const char* reason) {
            try { firmware::parse_hex(hex); }
            catch (const std::runtime_error& error) {
                QVERIFY2(QString(error.what()).contains(reason), error.what());
                return;
            }
            QFAIL(qPrintable(QString("accepted, expected: %1").arg(reason)));
        };
        auto damaged = intel_hex(image);
        damaged[20] = damaged[20] == '0' ? '1' : '0';
        refused(damaged, "damaged");
        refused(intel_hex(image, false), "no end record");
        refused(intel_hex(image) + hex_record(0, 0, "x"), "after its end record");
        refused(intel_hex(image.first(0x100), false) + hex_record(0, 0x6ff8, QByteArray(16, 'x')) + hex_record(1, 0, {}), "does not fit");
        refused(hex_record(4, 0, QByteArray::fromHex("0001")) + intel_hex(image.first(16)), "does not fit");
        refused(intel_hex(QByteArray(image).replace("GBCR-AVR-V", "XXXX-XXX-X")), "no GBCR-AVR identity");
        refused(intel_hex(QByteArray(image).replace(0, 2, QByteArray(2, '\0'))), "interrupt vector");
        refused(intel_hex(firmware_image("3.x")), "version cannot be read");
        refused("<!DOCTYPE html>\n<html>Not Found</html>\n", "not an Intel HEX record");
        refused(hex_record(1, 0, {}), "contains no firmware");
        refused(hex_record(9, 0, "ab") + hex_record(1, 0, {}), "unknown record type");
        if (qEnvironmentVariableIsSet("GBCR_FIRMWARE_HEX")) { // a real build, such as firmware/32u4/build/release/gbcr.hex
            QFile file(qEnvironmentVariable("GBCR_FIRMWARE_HEX"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto real = firmware::parse_hex(file.readAll());
            qInfo() << "firmware" << real.version.toString() << real.data.size() << "bytes";
            QCOMPARE(int(real.version.majorVersion()), FIRMWARE_MAJOR);
        }
    }
    void firmware_releases_are_filtered_and_sorted() {
        auto release = [](const QString& tag, bool draft = false, bool prerelease = false, const QString& asset = {}) {
            auto file = [](const QString& name) {
                return QJsonObject{{"name", name}, {"browser_download_url", "https://example.org/" + name}};
            };
            return QJsonObject{{"tag_name", tag}, {"draft", draft}, {"prerelease", prerelease},
                               {"html_url", "https://example.org/" + tag},
                               {"assets", QJsonArray{file("gbcr-usb-only-" + tag + ".hex"),
                                                     file(asset.isEmpty() ? "gbcr-" + tag + ".hex" : asset)}}};
        };
        const QJsonArray entries = {
            release("v3.1.0"), release("v3.10.0"), release("v3.2.0"), release("v3.3.0", true),
            release("v3.4.0", false, true), release("v2.9.0"), release("v4.0.0"), release("v3.5"),
            release("v3.6.0", false, false, "firmware.zip"), release("3.7.0"),
        };
        const auto releases = firmware::parse_releases(QJsonDocument(entries).toJson(), 3);
        QCOMPARE(releases.size(), 3);
        QCOMPARE(releases[0].version, QVersionNumber(3, 10, 0));
        QCOMPARE(releases[1].tag, QString("v3.2.0"));
        QCOMPARE(releases[1].hex, QUrl("https://example.org/gbcr-v3.2.0.hex"));
        QCOMPARE(releases[1].page, QUrl("https://example.org/v3.2.0"));
        QCOMPARE(releases[2].version, QVersionNumber(3, 1, 0));
        QVERIFY_EXCEPTION_THROWN(firmware::parse_releases("{\"message\":\"API rate limit exceeded\"}", 3), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(firmware::parse_releases("<html>", 3), std::runtime_error);
        QCOMPARE(firmware::parse_releases("[]", 3).size(), 0);
    }
    void firmware_dialog_lists_downloads_and_confirms() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto write = [&](const QString& name, const QByteArray& bytes) {
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(bytes);
        };
        auto url = [&](const QString& name) { return QUrl::fromLocalFile(dir.filePath(name)); };
        write("gbcr-v3.2.0.hex", intel_hex(firmware_image("3.2.0")));
        write("gbcr-v3.1.0.hex", intel_hex(firmware_image("3.0.9"))); // a mislabelled download
        write("releases.json", QString(R"([
            {"tag_name":"v3.1.0","draft":false,"prerelease":false,"html_url":"","assets":[{"name":"gbcr-v3.1.0.hex","browser_download_url":"%1"}]},
            {"tag_name":"v3.2.0","draft":false,"prerelease":false,"html_url":"","assets":[{"name":"gbcr-v3.2.0.hex","browser_download_url":"%2"}]}
        ])").arg(url("gbcr-v3.1.0.hex").toString(), url("gbcr-v3.2.0.hex").toString()).toUtf8());

        {   // Connected reader with firmware 3.1.0: it needs the reset button.
            FirmwareDialog dialog("COM-TEST", 115200, "GBCR-AVR-V3.1.0", nullptr, url("releases.json"));
            dialog.show();
            auto* releases = dialog.findChild<QComboBox*>("firmwareReleases");
            auto* status = dialog.findChild<QLabel*>("firmwareStatus");
            auto* install = dialog.findChild<QPushButton*>("installFirmware");
            QVERIFY(dialog.findChild<QLabel*>("firmwareReader")->text().contains("press its reset button"));
            QTRY_COMPARE(releases->count(), 2);
            QCOMPARE(releases->itemText(0), QString("Firmware 3.2.0 (newest)"));
            QCOMPARE(releases->itemText(1), QString("Firmware 3.1.0 (installed)"));
            QCOMPARE(status->text(), QString("Firmware 3.2.0 is available."));
            QVERIFY(install->isEnabled());
            if (qEnvironmentVariableIsSet("GBCR_CAPTURE_DIR"))
                dialog.grab().save(qEnvironmentVariable("GBCR_CAPTURE_DIR") + "/firmware.png");

            QString question;
            QTimer::singleShot(0, &dialog, [&] { // decline in the confirmation, once it opens
                std::function<void()> answer = [&] {
                    for (auto* box : dialog.findChildren<QMessageBox*>()) {
                        question = box->text();
                        box->button(QMessageBox::Cancel)->click();
                        return;
                    }
                    QTimer::singleShot(20, &dialog, answer);
                };
                answer();
            });
            install->click();
            QTRY_VERIFY(!question.isEmpty());
            QVERIFY(question.contains("Install reader firmware 3.2.0 (release v3.2.0, 7232 bytes)?"));
            QVERIFY(question.contains("The reader has firmware 3.1.0 now."));
            QVERIFY(question.contains("press the reset button"));
            QTRY_VERIFY(install->isEnabled());
            QVERIFY(!dialog.findChild<QProgressBar*>()->isVisible()); // declined: nothing started
            QVERIFY(!dialog.updated());

            releases->setCurrentIndex(1);
            install->click();
            QTRY_VERIFY(status->text().startsWith("Download failed"));
            QVERIFY(status->text().contains("contains firmware 3.0.9, not 3.1.0"));
        }
        {   // Firmware 3.2.0 restarts by itself and is the newest.
            FirmwareDialog dialog("COM-TEST", 115200, "GBCR-AVR-V3.2.0", nullptr, url("releases.json"));
            QVERIFY(dialog.findChild<QLabel*>("firmwareReader")->text().contains("restarts into its bootloader by itself"));
            QTRY_COMPARE(dialog.findChild<QLabel*>("firmwareStatus")->text(), QString("Your reader has the newest firmware."));
        }
        {   // Offline: files still work.
            FirmwareDialog dialog({}, 115200, {}, nullptr, url("missing.json"));
            auto* status = dialog.findChild<QLabel*>("firmwareStatus");
            QVERIFY(dialog.findChild<QLabel*>("firmwareReader")->text().contains("not connected"));
            QTRY_VERIFY(status->text().startsWith("The firmware list could not be loaded"));
            QVERIFY(!dialog.findChild<QPushButton*>("installFirmware")->isEnabled());
            QVERIFY(dialog.findChild<QPushButton*>("firmwareFromFile")->isEnabled());
        }
    }
    void metadata_bounds_and_bank_counts() {
        GameboyData info;
        QCOMPARE(info.get_nr_banks(6), 128u);
        QCOMPARE(info.get_nr_ram_banks(5), uint8_t(8));
        info.get_type(0xfc); QCOMPARE(info.get_mapper_id(), 5u);
        info.get_type(0x08); QCOMPARE(info.get_mapper_id(), 0u);
        info.get_type(0x04); QCOMPARE(info.get_mapper_id(), 255u);
        QVERIFY_EXCEPTION_THROWN(info.get_nr_ram_banks(255), std::out_of_range);
        QVERIFY_EXCEPTION_THROWN(info.get_ram_size_kb(255), std::out_of_range);
    }
    void invalid_camera_save_is_rejected() {
        QVERIFY_EXCEPTION_THROWN(GameboyCamera(QByteArray(256, '\0')), std::runtime_error);
        GameboyCamera camera(QByteArray(131072, '\0'));
        QCOMPARE(camera.findChild<QListWidget*>()->currentRow(), 0);
    }
    void worker_reports_failed_open() {
        CartridgeRequest request;
        request.port = "GBCR_NONEXISTENT_PORT";
        CartridgeJob job(request);
        job.start(); QVERIFY(job.wait(5000));
        QVERIFY(!job.error().isEmpty());
        QVERIFY(job.data().isEmpty());
    }
};
QTEST_MAIN(GuiTests)
#include "gui_tests.moc"
