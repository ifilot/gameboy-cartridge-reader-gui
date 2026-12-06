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

#ifndef FIRMWAREUPDATE_H
#define FIRMWAREUPDATE_H

#include <QByteArray>
#include <QList>
#include <QString>
#include <QThread>
#include <QUrl>
#include <QVersionNumber>

/* Updating the reader's firmware through its Caterina USB bootloader (AVR109),
 * which occupies the 4 KiB boot section of the ATmega32U4. The reset button
 * starts it; firmware 3.2.0 and later also restart into it on BOOTLOAD. */
namespace firmware {

constexpr int application_size = 0x7000;   ///< Flash below the boot section.
const QVersionNumber bootload_version(3, 2, 0); ///< First firmware with BOOTLOAD.

/** @brief A reader firmware image from an Intel HEX file. */
struct Image {
    QByteArray data;        ///< Flash contents from address 0; gaps are 0xFF.
    QVersionNumber version; ///< From its GBCR-AVR-Vx.y.z identity string.
};

/** @brief Parse and check a firmware HEX file before anything touches the reader.
 * @param[in] text Intel HEX text.
 * @return The image; throws std::runtime_error for a damaged file, one that does not fit
 *         below the bootloader, or one that is not GBCR reader firmware.
 */
Image parse_hex(const QByteArray& text);

/** @brief A published firmware release (GitHub release of gameboy-cartridge-reader). */
struct Release {
    QVersionNumber version;
    QString tag;            ///< vX.Y.Z
    QUrl hex;               ///< gbcr-vX.Y.Z.hex
    QUrl page;              ///< Release page with its notes.
};

/** @brief The releases this GUI can use, newest first.
 * @param[in] json GitHub's /repos/{owner}/{repo}/releases response.
 * @param[in] major Protocol major version the GUI speaks; others are left out.
 * @return Published, non-prerelease releases with a gbcr-vX.Y.Z.hex asset; throws for invalid JSON.
 */
QList<Release> parse_releases(const QByteArray& json, int major);

/** @brief Where releases are listed. */
QUrl releases_url();

/** @brief Inputs of one firmware update. */
struct Request {
    Image image;
    QString reader_port;     ///< The reader's port, to ask firmware 3.2+ for BOOTLOAD; may be empty.
    int reader_baudrate = 115200;
    QString bootloader_port; ///< Tests: use this port instead of looking for the bootloader.
    QString new_reader_port; ///< Tests: use this port instead of looking for the restarted reader.
    int bootloader_wait_ms = 90000; ///< How long to wait for the bootloader (reset button).
};

/** @brief One firmware update on a background thread, with its own serial ports.
 * Result access is valid after finished() and wait(). Cancelling is honoured while
 * waiting for the bootloader; once erasing has started the update runs to its end.
 */
class Job final : public QThread {
    Q_OBJECT
public:
    explicit Job(Request request, QObject* parent = nullptr);
    const QString& error() const { return error_; }
    bool cancelled() const { return cancelled_; }
    /** @brief The restarted reader's identity, such as GBCR-AVR-V3.2.0; empty if it did not return. */
    const QString& identity() const { return identity_; }
    /** @brief True when the reader was asked to restart into the bootloader (firmware 3.2+). */
    bool used_bootload() const { return used_bootload_; }

signals:
    /** @brief The reader must be restarted by hand: ask for the reset button. */
    void reset_needed();
    /** @brief Progress of the current phase. */
    void progress(int done, int total, const QString& phase);

protected:
    void run() override;

private:
    Request request_;
    QString error_, identity_;
    bool cancelled_ = false, used_bootload_ = false;
    /** @brief Ask a reader with BOOTLOAD support to restart into its bootloader.
     * @return True when the command was sent and echoed.
     */
    bool request_bootloader();
    /** @brief Wait for a port with the reader's USB ID, with (reader) or without (bootloader) serial number. */
    QString wait_for_port(bool bootloader, int timeout_ms);
    /** @brief Erase, write, verify and start the image with the bootloader on port. */
    void flash(const QString& port);
};

} // namespace firmware
#endif
