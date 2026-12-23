/*
 * Copyright 2026 Jack Lau
 * Email: jacklau1222gm@gmail.com
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "update_dialog.h"
#include "update_manager.h"

#include <QDesktopServices>
#include <QEvent>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>

using State = UpdateManager::State;
using ErrorCode = UpdateManager::ErrorCode;

UpdateDialog::UpdateDialog(UpdateManager *manager, std::function<bool()> busyCheck, QWidget *parent)
    : QDialog(parent), updateManager(manager), busyCheckCallback(std::move(busyCheck)) {
    resize(620, 420);
    auto layout = new QVBoxLayout(this);
    statusLabel = new QLabel(this);
    QFont heading = statusLabel->font();
    heading.setBold(true);
    statusLabel->setFont(heading);
    versionLabel = new QLabel(this);
    detailLabel = new QLabel(this);
    for (auto label : {statusLabel, versionLabel, detailLabel}) {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        layout->addWidget(label);
    }
    notes = new QTextBrowser(this);
    notes->setOpenLinks(false);
    layout->addWidget(notes, 1);
    progress = new QProgressBar(this);
    transferLabel = new QLabel(this);
    layout->addWidget(progress);
    layout->addWidget(transferLabel);
    auto links = new QHBoxLayout;
    auto actions = new QHBoxLayout;
    layout->addLayout(links);
    layout->addLayout(actions);
    auto button = [this](QHBoxLayout *row) {
        auto item = new QPushButton(this);
        item->setAutoDefault(false);
        row->addWidget(item);
        return item;
    };
    releaseButton = button(links);
    fileButton = button(links);
    links->addStretch();
    skipButton = button(actions);
    actions->addStretch();
    checkButton = button(actions);
    downloadButton = button(actions);
    installButton = button(actions);
    cancelButton = button(actions);
    closeButton = button(actions);

    connect(manager, &UpdateManager::StateChanged, this, [this] {
        bytesReceived = bytesTotal = 0;
        RetranslateUi();
    });
    connect(manager, &UpdateManager::DownloadProgress, this, &UpdateDialog::RenderProgress);
    connect(downloadButton, &QPushButton::clicked, manager, &UpdateManager::DownloadUpdate);
    connect(cancelButton, &QPushButton::clicked, manager, &UpdateManager::CancelDownload);
    connect(installButton, &QPushButton::clicked, this, [this] {
        if (CanInstall())
            updateManager->InstallDownloadedUpdate();
    });
    connect(checkButton, &QPushButton::clicked, this, [manager] { manager->CheckForUpdates(true); });
    connect(skipButton, &QPushButton::clicked, this, [this] {
        updateManager->SkipVersion();
        hide();
    });
    connect(releaseButton, &QPushButton::clicked, this, [manager] {
        QDesktopServices::openUrl(manager->GetRelease().htmlUrl);
    });
    connect(fileButton, &QPushButton::clicked, this, [this] {
        const auto type = updateManager->GetPlatform().installType;
        if ((type == InstallType::WindowsInnoSetup || type == InstallType::WindowsMsi) && !CanInstall())
            return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(updateManager->GetDownloadedPath()));
    });
    connect(closeButton, &QPushButton::clicked, this, &UpdateDialog::reject);
    RetranslateUi();
}

QString UpdateDialog::ErrorMessage() const {
    switch (updateManager->GetErrorCode()) {
    case ErrorCode::InvalidUrl: return tr("The update URL must use HTTPS.");
    case ErrorCode::NoTls: return tr("TLS support is unavailable. A secure connection is required.");
    case ErrorCode::Timeout: return tr("The update request timed out.");
    case ErrorCode::Network: return tr("The network request failed.");
    case ErrorCode::RateLimit: return tr("GitHub's request limit was reached. Try again later.");
    case ErrorCode::HttpError: return tr("Unexpected HTTP status");
    case ErrorCode::InvalidRelease: return tr("GitHub returned invalid release information.");
    case ErrorCode::FileError: return tr("Cannot read or save the package. Check permissions and free space.");
    case ErrorCode::SizeMismatch: return tr("The download size is incorrect. Download the package again.");
    case ErrorCode::DigestMismatch: return tr("SHA-256 verification failed. The download was deleted.");
    case ErrorCode::HelperFailed: return tr("Cannot start the updater. Close other copies or install the package manually.");
    case ErrorCode::NoError: return {};
    }
    return {};
}

void UpdateDialog::RetranslateUi() {
    setWindowTitle(tr("Software Update"));
    const auto &release = updateManager->GetRelease();
    const auto &platform = updateManager->GetPlatform();
    State state = updateManager->GetState();
    bool available = state == State::UpdateAvailable;
    bool ready = state == State::ReadyToInstall;
    bool downloading = state == State::Downloading;
    bool verifying = state == State::Verifying;
    bool compatible = !release.selectedAsset.name.isEmpty();
    bool automatic = platform.canAutoInstall;

    QString status, detail;
    switch (state) {
    case State::Idle: status = tr("Check for a new version of OpenConverter"); break;
    case State::Checking: status = tr("Checking for updates..."); break;
    case State::UpdateAvailable: status = tr("A new version is available"); break;
    case State::AlreadyCurrent: status = tr("OpenConverter is up to date"); break;
    case State::Downloading: status = tr("Downloading update..."); break;
    case State::Verifying: status = tr("Verifying SHA-256..."); break;
    case State::ReadyToInstall: status = tr("Download complete"); break;
    case State::Installing: status = tr("Restarting OpenConverter..."); break;
    case State::Error:
        status = tr("Update failed");
        detail = ErrorMessage() + " " + updateManager->GetErrorDetail();
        break;
    }
    if (available && !compatible)
        detail = tr("No compatible package is available. Visit the release page for other options.");
    else if ((available || ready) && !automatic)
        detail = UpdateManager::tr(platform.autoInstallBlockedReason.toUtf8().constData());
    statusLabel->setText(status);
    detailLabel->setText(detail);
    detailLabel->setVisible(!detail.isEmpty());
    versionLabel->setText(release.version.isEmpty() ? tr("Current version %1").arg(OC_VERSION) :
                          tr("Current version %1    Latest version %2").arg(OC_VERSION, release.version));
    notes->setVisible(!release.releaseNotes.isEmpty());
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    notes->setMarkdown(release.releaseNotes);
#else
    notes->setPlainText(release.releaseNotes);
#endif
    progress->setVisible(downloading || verifying);
    transferLabel->setVisible(downloading);
    RenderProgress(bytesReceived, bytesTotal);
    downloadButton->setText(automatic ? tr("Download && Install") : tr("Download Package"));
    downloadButton->setVisible(available && compatible);
    installButton->setText(tr("Install && Restart"));
    installButton->setVisible(ready && automatic);
    cancelButton->setText(tr("Cancel Download"));
    cancelButton->setVisible(downloading || verifying);
    skipButton->setText(tr("Skip This Version"));
    skipButton->setVisible(available);
    releaseButton->setText(tr("Open Release Page"));
    releaseButton->setVisible(!release.htmlUrl.isEmpty());
    fileButton->setText(tr("Open Downloaded File"));
    fileButton->setVisible((ready && !automatic) || (state == State::Error &&
                           updateManager->GetErrorCode() == ErrorCode::HelperFailed));
    checkButton->setText(tr("Check Again"));
    checkButton->setVisible(state == State::Error || state == State::AlreadyCurrent || state == State::Idle || available);
    closeButton->setText(tr("Close"));
}

void UpdateDialog::RenderProgress(qint64 received, qint64 total) {
    bytesReceived = received;
    bytesTotal = total;
    progress->setRange(0, total > 0 ? 100 : 0);
    if (total > 0)
        progress->setValue(int(100.0 * received / total));
    auto mb = [](qint64 bytes) { return QString::number(bytes / 1048576.0, 'f', 1); };
    transferLabel->setText(total > 0 ? tr("%1 of %2 MiB").arg(mb(received), mb(total)) :
                           tr("%1 MiB downloaded").arg(mb(received)));
}

bool UpdateDialog::CanInstall() {
    if (busyCheckCallback && busyCheckCallback()) {
        QMessageBox::warning(this, windowTitle(),
            tr("Cannot install update while a conversion or installation is in progress. Wait for it to finish."));
        return false;
    }
    if (updateManager->HasOtherRunningInstances()) {
        QMessageBox::warning(this, windowTitle(),
            tr("Another instance of OpenConverter is currently running. Close it before installing."));
        return false;
    }
    return true;
}

void UpdateDialog::reject() {
    State state = updateManager->GetState();
    if (state == State::Downloading || state == State::Verifying) {
        if (QMessageBox::question(this, windowTitle(), tr("Cancel the download and close this window?"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        updateManager->CancelDownload();
    }
    QDialog::reject();
}

void UpdateDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        RetranslateUi();
}
