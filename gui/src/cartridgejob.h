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

#ifndef CARTRIDGEJOB_H
#define CARTRIDGEJOB_H

#include <QByteArray>
#include <QString>
#include <QThread>
#include "cartflash.h"
#include <cstdint>

class SerialInterface;

/** @brief A writable cartridge as detected by cart_detect() (cli/src/cart.c), or why none was. */
struct FlashCartridge {
    /** @brief The two boards: the simple 32 KiB SST39SF010 and the ATF1502 banked cartridge. */
    enum class Board { None, Simple, Atf1502 };
    Board board = Board::None;
    QString chip;            ///< SST39SF010, SST39SF020 or SST39SF040.
    unsigned int banks = 0;  ///< Usable 16 KiB banks: 2 for the simple board.
    QString note;            ///< Why no writable cartridge was found; empty when found or not yet detected.
    /** @brief Report whether detection found one of the two boards. */
    bool found() const { return board != Board::None; }
    /** @brief Short description such as "ATF1502 · SST39SF040 · 512 KiB". */
    QString summary() const;
};

/** @brief Immutable inputs copied into one exclusive reader operation. */
struct CartridgeRequest {
    /** Header also detects a writable cartridge; DetectFlash only does that. */
    enum class Task { Connect, Header, DetectFlash, BackupRom, BackupSave, RestoreSave, FlashRom };
    Task task = Task::Connect;
    QString port;
    int baudrate = 115200;
    QByteArray payload;
    /** FlashRom: the cartridge the user confirmed, which must still be inserted.
     *  BackupRom: an ATF1502 cartridge is read through its own bank register. */
    FlashCartridge flash;
    unsigned int mapper = 0;
    unsigned int rom_banks = 2;
    unsigned int ram_banks = 0;
    unsigned int ram_kib = 0;
};

/** @brief Background operation with a thread-local serial client and bounded I/O.
 * Result access is valid only after finished() and wait(). Configure before start;
 * requestInterruption() cancels between blocks. Writes may then be partial.
 */
class CartridgeJob final : public QThread {
    Q_OBJECT
public:
    /** @brief Copy an operation's inputs; the optional parent owns the job.
     * @param[in] request Complete operation inputs, not shared mutable state.
     * @param[in] parent Optional owner; do not destroy while the job runs.
     */
    explicit CartridgeJob(CartridgeRequest request, QObject* parent = nullptr);
    /** @brief Return operation data after the thread has finished.
     * @return Header, ROM, or save bytes; empty for operations without a payload result.
     */
    const QByteArray& data() const { return data_; }
    /** @brief Return a caught operation failure after the thread finishes.
     * @return Error text, or empty on success/cancellation.
     */
    const QString& error() const { return error_; }
    /** @brief Return the validated reader identity after the thread finishes.
     * @return Firmware identity, or empty if identity validation failed.
     */
    const QString& identity() const { return identity_; }
    /** @brief Return the firmware timestamp after the thread finishes.
     * @return Timestamp for a connection operation, otherwise empty.
     */
    const QString& build_time() const { return build_time_; }
    /** @brief Return the writable cartridge detected by Header, DetectFlash or FlashRom.
     * @return Detection result; not found, with a note, for other cartridges.
     */
    const FlashCartridge& flash() const { return flash_; }
    /** @brief Report whether interruption stopped this operation.
     * @return True only after a requested cancellation was observed.
     */
    bool cancelled() const { return cancelled_; }

signals:
    /** @brief Report completed blocks on the GUI thread through a queued connection.
     * @param[in] completed Completed block count.
     * @param[in] total Total blocks in the current phase.
     * @param[in] phase Human-readable phase, such as Reading ROM or Verifying ROM.
     */
    void progress(int completed, int total, const QString& phase);

protected:
    /** @brief Run one operation, catching failures and closing serial resources before finished(). */
    void run() override;

private:
    CartridgeRequest request_;
    QByteArray data_;
    QString error_, identity_, build_time_;
    FlashCartridge flash_;
    bool cancelled_ = false;
    /** @brief Stop at a block boundary when requestInterruption() was called. */
    void check_cancelled();
    /** @brief Detect a writable cartridge into flash_ with the shared cartridge code.
     * @return True when one was found; false, with flash_.note, for any other cartridge.
     * Throws only when the serial session itself failed.
     */
    bool detect_flash(SerialInterface& serial, reader_t& reader, cart_t& cart);
    /** @brief Erase, program and verify the request's ROM on the confirmed writable cartridge. */
    void write_flash(SerialInterface& serial);
    /** @brief Read the request's ROM banks from an ATF1502 cartridge through its bank register. */
    void read_flash(SerialInterface& serial);
    /** @brief Turn a cart.c failure into Cancelled or an exception carrying cf_error().
     * @param[in] rc Return value of a cart.c call; nothing happens for 0.
     */
    void check(int rc);
};
#endif
