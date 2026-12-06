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

#ifndef FIRMWAREDIALOG_H
#define FIRMWAREDIALOG_H

#include <QDialog>
#include "firmwareupdate.h"

class QComboBox;
class QLabel;
class QNetworkAccessManager;
class QProgressBar;
class QPushButton;

/** @brief Help → Update reader firmware: pick a published release or a HEX file and install it.
 * The reader must not be in use by the main window while this dialog runs an update.
 */
class FirmwareDialog final : public QDialog {
    Q_OBJECT
public:
    /** @brief Build the dialog and start fetching the release list.
     * @param[in] reader_port Reader to ask for BOOTLOAD; empty to rely on the reset button.
     * @param[in] baudrate The reader's baud rate.
     * @param[in] identity The reader's identity (GBCR-AVR-Vx.y.z) when known, else empty.
     * @param[in] parent Optional owner.
     * @param[in] releases Where to list releases; tests use a file URL.
     */
    FirmwareDialog(const QString& reader_port, int baudrate, const QString& identity, QWidget* parent = nullptr,
                   const QUrl& releases = firmware::releases_url());
    /** @brief True once an update finished with verified firmware. */
    bool updated() const { return updated_; }
protected:
    void reject() override;
private:
    QString reader_port_;
    int baudrate_;
    QVersionNumber current_;
    QUrl releases_url_;
    QList<firmware::Release> releases_;
    QNetworkAccessManager* network_;
    QComboBox* release_box_;
    QLabel *reader_label_, *status_, *instruction_;
    QPushButton *install_, *from_file_, *close_;
    QProgressBar* progress_;
    firmware::Job* job_ = nullptr;
    bool downloading_ = false, updated_ = false;
    /** @brief Fetch and show the releases this GUI can use. */
    void fetch_releases();
    /** @brief Download the selected release, then install it. */
    void install_release();
    /** @brief Choose a HEX file, then install it. */
    void install_file();
    /** @brief Confirm, then flash a checked image on a background job. */
    void install(const firmware::Image& image, const QString& source);
    /** @brief Report the finished job and restore the controls. */
    void finish();
    /** @brief Enable the controls that fit the current state. */
    void update_controls();
};
#endif
