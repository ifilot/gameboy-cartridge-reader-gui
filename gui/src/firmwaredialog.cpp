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

#include "firmwaredialog.h"
#include "cartflash.h"
#include "config.h"
#include "uistyle.h"
#include <QComboBox>
#include <QDebug>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

namespace {
/** @brief A request GitHub accepts: it wants a User-Agent. */
QNetworkRequest github_request(const QUrl& url)
{
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GBCR/%1").arg(PROGRAM_VERSION));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(20000);
    return request;
}
QLabel* text_label(const QString& text = {})
{
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}
}

FirmwareDialog::FirmwareDialog(const QString& reader_port, int baudrate, const QString& identity, QWidget* parent,
                               const QUrl& releases)
    : QDialog(parent), reader_port_(reader_port), baudrate_(baudrate), releases_url_(releases),
      network_(new QNetworkAccessManager(this))
{
    setObjectName("firmwareDialog");
    setWindowTitle(tr("Update reader firmware"));
    resize(520, 340);
    const auto match = QRegularExpression(QStringLiteral("GBCR-AVR-V(\\d+\\.\\d+\\.\\d+)")).match(identity);
    if (match.hasMatch()) current_ = QVersionNumber::fromString(match.captured(1));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 18);
    layout->setSpacing(12);
    auto* title = new QLabel(tr("Reader firmware"));
    auto font = title->font(); font.setBold(true); font.setPointSizeF(font.pointSizeF() + 4); title->setFont(font);
    layout->addWidget(title);
    reader_label_ = text_label(); reader_label_->setObjectName("firmwareReader");
    if (!current_.isNull())
        reader_label_->setText(current_ >= firmware::bootload_version
            ? tr("Your reader has firmware %1. It restarts into its bootloader by itself.").arg(current_.toString())
            : tr("Your reader has firmware %1. To update it you press its reset button once when asked.").arg(current_.toString()));
    else
        reader_label_->setText(tr("The reader is not connected, so its firmware is unknown. To update it you press its "
                                  "reset button once when asked."));
    layout->addWidget(reader_label_);

    auto* row = new QHBoxLayout;
    release_box_ = new QComboBox; release_box_->setObjectName("firmwareReleases");
    release_box_->setPlaceholderText(tr("Checking for firmware…"));
    row->addWidget(release_box_, 1);
    install_ = new QPushButton(tr("Install")); install_->setObjectName("installFirmware");
    install_->setIcon(ui::icon(ui::Glyph::Download));
    row->addWidget(install_);
    layout->addLayout(row);
    status_ = text_label(); status_->setObjectName("firmwareStatus");
    ui::mute(status_, true);
    layout->addWidget(status_);
    instruction_ = text_label(); instruction_->setObjectName("firmwareInstruction");
    auto bold = instruction_->font(); bold.setBold(true); instruction_->setFont(bold);
    instruction_->hide();
    layout->addWidget(instruction_);
    progress_ = new QProgressBar; progress_->setTextVisible(false); progress_->hide();
    layout->addWidget(progress_);
    layout->addStretch();

    auto* buttons = new QHBoxLayout;
    from_file_ = new QPushButton(tr("Install from file…")); from_file_->setObjectName("firmwareFromFile");
    from_file_->setIcon(ui::icon(ui::Glyph::Folder));
    from_file_->setToolTip(tr("Install a firmware .hex file, such as your own build or the USB-only diagnostic image."));
    buttons->addWidget(from_file_);
    buttons->addStretch();
    close_ = new QPushButton(tr("Close"));
    buttons->addWidget(close_);
    layout->addLayout(buttons);

    connect(install_, &QPushButton::clicked, this, &FirmwareDialog::install_release);
    connect(from_file_, &QPushButton::clicked, this, &FirmwareDialog::install_file);
    connect(close_, &QPushButton::clicked, this, &FirmwareDialog::reject);
    connect(release_box_, &QComboBox::currentIndexChanged, this, &FirmwareDialog::update_controls);
    update_controls();
    QTimer::singleShot(0, this, &FirmwareDialog::fetch_releases);
}

void FirmwareDialog::fetch_releases()
{
    status_->setText(tr("Checking for firmware…"));
    auto* reply = network_->get(github_request(releases_url_));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        try {
            if (reply->error() != QNetworkReply::NoError) throw std::runtime_error(reply->errorString().toStdString());
            releases_ = firmware::parse_releases(reply->readAll(), FIRMWARE_MAJOR);
        } catch (const std::exception& error) {
            status_->setText(tr("The firmware list could not be loaded (%1). You can still install a downloaded .hex file.")
                             .arg(QString::fromUtf8(error.what())));
            release_box_->setPlaceholderText(tr("No firmware list"));
            update_controls();
            return;
        }
        release_box_->clear();
        for (qsizetype i = 0; i < releases_.size(); ++i) {
            QString label = tr("Firmware %1").arg(releases_[i].version.toString());
            if (i == 0) label += tr(" (newest)");
            if (releases_[i].version == current_) label += tr(" (installed)");
            release_box_->addItem(label);
        }
        release_box_->setCurrentIndex(releases_.isEmpty() ? -1 : 0); // with a placeholder nothing is selected by itself
        if (releases_.isEmpty()) {
            release_box_->setPlaceholderText(tr("No firmware %1.x found").arg(FIRMWARE_MAJOR));
            status_->setText(tr("No published firmware fits this version of the GUI."));
        } else if (!current_.isNull() && releases_.first().version <= current_) {
            status_->setText(tr("Your reader has the newest firmware."));
        } else {
            status_->setText(tr("Firmware %1 is available.").arg(releases_.first().version.toString()));
        }
        update_controls();
    });
}

void FirmwareDialog::install_release()
{
    const int index = release_box_->currentIndex();
    if (index < 0 || index >= releases_.size() || job_ || downloading_) return;
    const auto release = releases_[index];
    downloading_ = true;
    status_->setText(tr("Downloading firmware %1…").arg(release.version.toString()));
    update_controls();
    auto* reply = network_->get(github_request(release.hex));
    connect(reply, &QNetworkReply::finished, this, [this, reply, release] {
        reply->deleteLater();
        downloading_ = false;
        try {
            if (reply->error() != QNetworkReply::NoError) throw std::runtime_error(reply->errorString().toStdString());
            const auto image = firmware::parse_hex(reply->readAll());
            if (image.version != release.version)
                throw std::runtime_error(QStringLiteral("The download contains firmware %1, not %2.")
                    .arg(image.version.toString(), release.version.toString()).toStdString());
            status_->clear();
            install(image, tr("release %1").arg(release.tag));
        } catch (const std::exception& error) {
            status_->setText(tr("Download failed: %1").arg(QString::fromUtf8(error.what())));
        }
        update_controls();
    });
}

void FirmwareDialog::install_file()
{
    const auto path = QFileDialog::getOpenFileName(this, tr("Choose reader firmware"), {}, tr("Firmware (*.hex)"));
    if (path.isEmpty()) return;
    try {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) throw std::runtime_error(file.errorString().toStdString());
        install(firmware::parse_hex(file.readAll()), QFileInfo(path).fileName());
    } catch (const std::exception& error) {
        QMessageBox box(QMessageBox::Critical, tr("Cannot use this file"), QString::fromUtf8(error.what()), QMessageBox::Ok, this);
        box.setTextFormat(Qt::PlainText);
        box.exec();
    }
}

void FirmwareDialog::install(const firmware::Image& image, const QString& source)
{
    const bool bootload = !reader_port_.isEmpty() && current_ >= firmware::bootload_version;
    QString text = tr("Install reader firmware %1 (%2, %3 bytes)?").arg(image.version.toString(), source).arg(image.data.size());
    if (!current_.isNull()) text += tr("\n\nThe reader has firmware %1 now.").arg(current_.toString());
    if (int(image.version.majorVersion()) != FIRMWARE_MAJOR)
        text += tr("\n\nThis GUI works with firmware %1.x: with firmware %2 it cannot use the reader.")
            .arg(FIRMWARE_MAJOR).arg(image.version.toString());
    text += bootload ? tr("\n\nThe reader restarts into its bootloader by itself.")
                     : tr("\n\nWhen asked, press the reset button on the reader once.");
    text += tr("\n\nIf the update is interrupted, the reader waits in its bootloader; install again.");
    QMessageBox box(QMessageBox::Question, tr("Install firmware?"), text, QMessageBox::Cancel | QMessageBox::Yes, this);
    box.setTextFormat(Qt::PlainText);
    box.setDefaultButton(QMessageBox::Cancel);
    if (box.exec() != QMessageBox::Yes) return;

    firmware::Request request;
    request.image = image;
    request.reader_port = reader_port_;
    request.reader_baudrate = baudrate_;
    job_ = new firmware::Job(request, this);
    connect(job_, &firmware::Job::reset_needed, this, [this] {
        instruction_->setText(tr("Press the reset button on the reader now."));
        instruction_->show();
    });
    connect(job_, &firmware::Job::progress, this, [this](int done, int total, const QString& phase) {
        if (total) instruction_->hide();
        progress_->setRange(0, total);
        progress_->setValue(done);
        status_->setText(phase);
    });
    connect(job_, &QThread::finished, this, &FirmwareDialog::finish);
    progress_->setRange(0, 0);
    progress_->show();
    update_controls();
    job_->start();
}

void FirmwareDialog::finish()
{
    auto* job = job_;
    job->wait();
    job_ = nullptr;
    job->deleteLater(); // results stay readable until control returns to the event loop
    progress_->hide();
    instruction_->hide();
    if (job->cancelled()) {
        status_->setText(tr("Cancelled before anything was changed."));
    } else if (!job->error().isEmpty()) {
        status_->setText(tr("The update failed."));
        QMessageBox box(QMessageBox::Critical, tr("Firmware update failed"), job->error(), QMessageBox::Ok, this);
        box.setTextFormat(Qt::PlainText);
        box.exec();
    } else {
        updated_ = true;
        const auto match = QRegularExpression(QStringLiteral("GBCR-AVR-V(\\d+\\.\\d+\\.\\d+)")).match(job->identity());
        if (match.hasMatch()) current_ = QVersionNumber::fromString(match.captured(1));
        status_->setText(job->identity().isEmpty()
            ? tr("Firmware written and verified. The reader has not reconnected yet; unplug it and plug it in again if it does not appear.")
            : tr("Firmware written and verified. The reader restarted as %1.").arg(job->identity()));
        reader_label_->setText(job->identity().isEmpty() ? reader_label_->text()
            : tr("Your reader has firmware %1.").arg(current_.toString()));
    }
    update_controls();
}

void FirmwareDialog::update_controls()
{
    const bool busy = job_ || downloading_;
    install_->setEnabled(!busy && release_box_->currentIndex() >= 0);
    from_file_->setEnabled(!busy);
    release_box_->setEnabled(!busy);
    close_->setText(job_ ? tr("Cancel") : tr("Close"));
    close_->setEnabled(!downloading_);
}

void FirmwareDialog::reject()
{
    if (job_) {
        // Only honoured while waiting for the bootloader; an update that started erasing finishes.
        job_->requestInterruption();
        status_->setText(tr("Cancelling… (an update that has started erasing finishes first)"));
        return;
    }
    QDialog::reject();
}
