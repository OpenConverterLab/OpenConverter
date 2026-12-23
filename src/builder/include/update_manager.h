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

#ifndef UPDATE_MANAGER_H
#define UPDATE_MANAGER_H

#include <QFile>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QProcessEnvironment>
#include <QTimer>
#include <QUrl>
#include <atomic>
#include <memory>

class QThread;

struct SemanticVersion {
    int major = 0, minor = 0, patch = 0, build = 0;
    bool hasBuild = false;
    QString prerelease;
    bool valid = false;
};

struct ReleaseAsset {
    QString name;
    QUrl downloadUrl;
    qint64 size = 0;
    QString sha256;
};

struct ReleaseInfo {
    QString version, tagName, releaseName, releaseNotes;
    QUrl htmlUrl;
    QString publishedAt;
    bool isDraft = false;
    bool isPrerelease = false;
    QList<ReleaseAsset> assets;
    ReleaseAsset selectedAsset;
};

enum class InstallType {
    MacOSAppBundle, WindowsInnoSetup, WindowsMsi, WindowsPortableZip,
    LinuxPortableTarball, LinuxLinglong, Unsupported
};

struct PlatformInfo {
    QString os, arch;
    InstallType installType = InstallType::Unsupported;
    QString appPath, launchPath;
    bool canAutoInstall = false;
    QString autoInstallBlockedReason;
    bool isPerMachineInstall = false;
};

class UpdateManager : public QObject {
    Q_OBJECT

public:
    enum class State {
        Idle, Checking, UpdateAvailable, AlreadyCurrent, Downloading,
        Verifying, ReadyToInstall, Installing, Error
    };
    enum class ErrorCode {
        NoError, InvalidUrl, NoTls, Timeout, Network, RateLimit, HttpError,
        InvalidRelease, FileError, SizeMismatch, DigestMismatch, HelperFailed
    };

    explicit UpdateManager(const QString &settingsPath, QObject *parent = nullptr);
    ~UpdateManager() override;

    static SemanticVersion ParseVersion(QString version);
    static int CompareVersions(const SemanticVersion &a, const SemanticVersion &b);
    bool ParseRelease(const QByteArray &data, ReleaseInfo &result) const;
    static PlatformInfo DetectCurrentPlatform();
    static bool IsSafePortableInstallDir(const QString &path);
    static ReleaseAsset SelectAssetForPlatform(const ReleaseInfo &release, const PlatformInfo &platform);
    static QString BuildWindowsEncodedCommand(InstallType type);
    static QByteArray BuildMacOSUpdaterScript();
    static QByteArray BuildLinuxUpdaterScript();

    State GetState() const { return state; }
    ErrorCode GetErrorCode() const { return errorCode; }
    QString GetErrorDetail() const { return errorDetail; }
    const ReleaseInfo &GetRelease() const { return release; }
    const PlatformInfo &GetPlatform() const { return platform; }
    QString GetDownloadedPath() const { return finalPath; }
    bool AutoCheckEnabled() const { return autoCheckEnabled; }
    void SetAutoCheckEnabled(bool enabled);
    void ReloadSettings();
    void SkipVersion();
    void CheckForUpdates(bool manual);
    void CancelCheck();
    void DownloadUpdate();
    void CancelDownload();
    void InstallDownloadedUpdate();

    bool AcquireInstanceLock();
    void ReleaseInstanceLock();
    bool HasOtherRunningInstances() const;
    QString GetUpdateErrorFilePath() const;
    QString ConsumePendingUpdateError();

signals:
    void StateChanged();
    void CheckStarted(bool manual);
    void UpdateAvailable(bool manual);
    void DownloadProgress(qint64 received, qint64 total);
    void DownloadCancelled();
    void DownloadFailed();
    void DownloadFinished();
    void InstallStarted();

private:
    friend class UpdateManagerTest;
    bool IsAllowedUrl(const QUrl &url) const;
    void SetState(State next);
    void Fail(ErrorCode code, const QString &detail = {});
    void Request(const QUrl &url, bool download);
    void StopRequest();
    void ReadChunk();
    void FinishRequest();
    void FinishCheck();
    void VerifyDownload();
    void StopVerification();
    void PublishDownload();
    void DiscardPartial();
    bool StartHelper();
    QProcessEnvironment WindowsEnvironment() const;

    QString settingsPath, instancesDir;
    std::unique_ptr<QLockFile> instanceLock, packageLock;
    bool autoCheckEnabled = true;
    qint64 lastCheckTimestamp = 0;
    QString skippedVersion;
    bool currentCheckIsManual = false;
    bool allowInsecureLoopbackForTesting = false;
    QUrl endpoint{"https://api.github.com/repos/OpenConverterLab/OpenConverter/releases/latest"};
    QString tempDir;
    State state = State::Idle;
    ErrorCode errorCode = ErrorCode::NoError;
    QString errorDetail;
    ReleaseInfo release;
    PlatformInfo platform;
    QNetworkAccessManager network;
    QNetworkReply *reply = nullptr;
    QTimer timeout;
    QFile partial;
    QString finalPath;
    bool downloadCancelled = false;
    QThread *verificationThread = nullptr;
    std::shared_ptr<std::atomic_bool> verificationCancelled;
    unsigned int checkGeneration = 0;
};

#endif // UPDATE_MANAGER_H
