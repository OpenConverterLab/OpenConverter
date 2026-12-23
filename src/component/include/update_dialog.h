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

#ifndef UPDATE_DIALOG_H
#define UPDATE_DIALOG_H

#include <QDialog>
#include <functional>

class QLabel;
class QProgressBar;
class QPushButton;
class QTextBrowser;
class UpdateManager;

class UpdateDialog : public QDialog {
    Q_OBJECT

public:
    UpdateDialog(UpdateManager *manager, std::function<bool()> busyCheck, QWidget *parent);
    void reject() override;

protected:
    void changeEvent(QEvent *event) override;

private:
    void RetranslateUi();
    void RenderProgress(qint64 received, qint64 total);
    bool CanInstall();
    QString ErrorMessage() const;

    UpdateManager *updateManager;
    std::function<bool()> busyCheckCallback;
    QLabel *statusLabel, *versionLabel, *detailLabel, *transferLabel;
    QTextBrowser *notes;
    QProgressBar *progress;
    QPushButton *downloadButton, *installButton, *cancelButton, *skipButton;
    QPushButton *releaseButton, *fileButton, *checkButton, *closeButton;
    qint64 bytesReceived = 0, bytesTotal = 0;
};

#endif // UPDATE_DIALOG_H
