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

#include "update_manager.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>
#include <array>

#ifdef Q_OS_MACOS
#include <mach-o/dyld.h>
#include <limits.h>
#elif defined(Q_OS_WIN)
#include <QLibrary>
#include <windows.h>
#include <msi.h>
#include <msiquery.h>
#elif defined(Q_OS_LINUX)
#include <unistd.h>
#endif

SemanticVersion UpdateManager::ParseVersion(QString version) {
    static const QRegularExpression pattern(
        R"(\A[vV]?([0-9]+)\.([0-9]+)(?:\.([0-9]+)(?:\.([0-9]+))?)?)"
        R"((?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\z)");
    auto match = pattern.match(version);
    if (!match.hasMatch())
        return {};

    SemanticVersion result;
    int index = 1;
    for (int *field : {&result.major, &result.minor, &result.patch, &result.build}) {
        QString number = match.captured(index++);
        if (number.isEmpty())
            break;
        bool ok;
        *field = number.toInt(&ok);
        if (!ok)
            return {};
    }
    result.hasBuild = !match.captured(4).isEmpty();
    result.prerelease = match.captured(5);
    result.valid = true;
    return result;
}

int UpdateManager::CompareVersions(const SemanticVersion &a, const SemanticVersion &b) {
    std::array<int, 4> left{a.major, a.minor, a.patch, a.build};
    std::array<int, 4> right{b.major, b.minor, b.patch, b.build};
    if (left != right)
        return left < right ? -1 : 1;
    if (a.prerelease.isEmpty() != b.prerelease.isEmpty())
        return a.prerelease.isEmpty() ? 1 : -1;

    const auto first = a.prerelease.split('.');
    const auto second = b.prerelease.split('.');
    static const QRegularExpression numeric("^[0-9]+$");
    static const QRegularExpression zeros("^0+");
    for (int i = 0; i < qMin(first.size(), second.size()); ++i) {
        QString x = first[i], y = second[i];
        bool nx = numeric.match(x).hasMatch(), ny = numeric.match(y).hasMatch();
        if (nx != ny)
            return nx ? -1 : 1;
        if (nx) {
            x.remove(zeros);
            y.remove(zeros);
            if (x.size() != y.size())
                return x.size() < y.size() ? -1 : 1;
        }
        if (x != y)
            return x < y ? -1 : 1;
    }
    return (first.size() > second.size()) - (first.size() < second.size());
}

bool UpdateManager::IsAllowedUrl(const QUrl &url) const {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty())
        return false;
    return url.scheme() == "https" ||
           (allowInsecureLoopbackForTesting && url.scheme() == "http" &&
            (url.host() == "127.0.0.1" || url.host() == "localhost"));
}

bool UpdateManager::ParseRelease(const QByteArray &data, ReleaseInfo &result) const {
    const auto json = QJsonDocument::fromJson(data).object();
    ReleaseInfo info;
    info.tagName = json["tag_name"].toString();
    info.version = info.tagName;
    if (info.version.startsWith('v', Qt::CaseInsensitive))
        info.version.remove(0, 1);
    info.htmlUrl = QUrl(json["html_url"].toString(), QUrl::StrictMode);
    if (!ParseVersion(info.tagName).valid || !IsAllowedUrl(info.htmlUrl) || !json["assets"].isArray())
        return false;
    info.releaseName = json["name"].toString();
    info.releaseNotes = json["body"].toString();
    info.publishedAt = json["published_at"].toString();
    info.isDraft = json["draft"].toBool();
    info.isPrerelease = json["prerelease"].toBool();

    static const QRegularExpression digestPattern(R"(\Asha256:([a-fA-F0-9]{64})\z)");
    static const QRegularExpression safeName(R"(\A[A-Za-z0-9][A-Za-z0-9._+-]*\z)");
    const auto assets = json["assets"].toArray();
    for (const auto &entry : assets) {
        const auto item = entry.toObject();
        ReleaseAsset asset;
        asset.name = item["name"].toString();
        asset.downloadUrl = QUrl(item["browser_download_url"].toString(), QUrl::StrictMode);
        if (!safeName.match(asset.name).hasMatch() || !IsAllowedUrl(asset.downloadUrl))
            continue;
        asset.size = item["size"].toVariant().toLongLong();
        QString digest = item["digest"].toString();
        asset.sha256 = digestPattern.match(digest).captured(1).toLower();
        if (!digest.isEmpty() && asset.sha256.isEmpty())
            continue;
        info.assets.append(asset);
    }
    result = info;
    return true;
}

ReleaseAsset UpdateManager::SelectAssetForPlatform(const ReleaseInfo &info, const PlatformInfo &p) {
    const bool arm = p.arch == "aarch64";
    if (!arm && p.arch != "x86_64")
        return {};
    QString name, fallback;
    if (p.os == "macos" && p.installType == InstallType::MacOSAppBundle) {
        name = "OpenConverter_macOS_" + p.arch + ".dmg";
        if (arm)
            fallback = R"(^OpenConverter_macOS_.*(aarch64|arm64).*\.dmg$)";
    } else if (p.os == "windows" && !arm) {
        switch (p.installType) {
        case InstallType::WindowsInnoSetup: name = "OpenConverter_win64_Setup.exe"; break;
        case InstallType::WindowsMsi: name = "OpenConverter_win64.msi"; break;
        case InstallType::WindowsPortableZip: name = "OpenConverter_win64.zip"; break;
        default: return {};
        }
    } else if (p.os == "linux") {
        if (p.installType == InstallType::LinuxPortableTarball)
            name = "OpenConverter_Linux_" + p.arch + ".tar.gz";
        if (p.installType == InstallType::LinuxLinglong)
            fallback = QString(R"(^io\.github\.openconverterlab_.*_%1_binary\.layer$)").arg(arm ? "arm64" : "x86_64");
    }
    for (const auto &asset : info.assets)
        if (!name.isEmpty() && asset.name == name)
            return asset;
    if (!fallback.isEmpty()) {
        QRegularExpression pattern(fallback);
        for (const auto &asset : info.assets)
            if (pattern.match(asset.name).hasMatch())
                return asset;
    }
    return {};
}

namespace {
bool CanWrite(const QString &path) {
    QTemporaryFile probe(QDir(path).filePath(".oc-write-XXXXXX"));
    return probe.open() && probe.write("1") == 1 && probe.flush();
}

#ifdef Q_OS_WIN
QString CleanWindowsPath(QString path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}

bool MatchesInno(HKEY hive, const QString &appDir) {
    HKEY key;
    const wchar_t *subkey = LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall\{8C6D3F2A-4B9E-4F1D-9A2B-7E5C1D8F3A4E}_is1)";
    if (RegOpenKeyExW(hive, subkey, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
        return false;

    wchar_t location[32768] = {};
    DWORD bytes = sizeof(location) - sizeof(wchar_t), type = 0;
    LONG result = RegQueryValueExW(key, L"InstallLocation", nullptr, &type,
                                   reinterpret_cast<BYTE *>(location), &bytes);
    RegCloseKey(key);
    return result == ERROR_SUCCESS && type == REG_SZ &&
           CleanWindowsPath(QString::fromWCharArray(location)) == CleanWindowsPath(appDir);
}

enum class Ownership { Owned, Separate, Unknown };

class MsiLookup {
    QLibrary library{"msi"};
#define RESOLVE_MSI(name) decltype(&::name) name = reinterpret_cast<decltype(&::name)>(library.resolve(#name))
    RESOLVE_MSI(MsiEnumRelatedProductsW);
    RESOLVE_MSI(MsiGetProductInfoW);
    RESOLVE_MSI(MsiOpenDatabaseW);
    RESOLVE_MSI(MsiDatabaseOpenViewW);
    RESOLVE_MSI(MsiViewExecute);
    RESOLVE_MSI(MsiViewFetch);
    RESOLVE_MSI(MsiRecordGetStringW);
    RESOLVE_MSI(MsiCloseHandle);
    RESOLVE_MSI(MsiEnumComponentsW);
    RESOLVE_MSI(MsiGetComponentPathW);
#undef RESOLVE_MSI

    QString ComponentPath(const wchar_t *product, const wchar_t *component) {
        std::wstring buffer(MAX_PATH, L'\0');
        DWORD size = DWORD(buffer.size());
        auto status = MsiGetComponentPathW(product, component, buffer.data(), &size);
        if (status == INSTALLSTATE_MOREDATA || int(status) == ERROR_MORE_DATA) {
            buffer.resize(++size);
            status = MsiGetComponentPathW(product, component, buffer.data(), &size);
        }
        return status == INSTALLSTATE_LOCAL ? QString::fromWCharArray(buffer.data()) : QString();
    }

    QString FromDatabase(const wchar_t *product) {
        if (!MsiGetProductInfoW || !MsiOpenDatabaseW || !MsiDatabaseOpenViewW ||
            !MsiViewExecute || !MsiViewFetch || !MsiRecordGetStringW || !MsiCloseHandle)
            return {};
        DWORD size = 32768;
        std::wstring package(size, L'\0');
        if (MsiGetProductInfoW(product, L"LocalPackage", package.data(), &size) != ERROR_SUCCESS)
            return {};

        MSIHANDLE db = 0, view = 0, row = 0;
        if (MsiOpenDatabaseW(package.data(), nullptr, &db) != ERROR_SUCCESS)
            return {};
        const wchar_t *query =
            L"SELECT `File`.`FileName`, `Component`.`ComponentId` FROM `File`, `Component` "
            L"WHERE `File`.`Component_` = `Component`.`Component`";
        QString path;
        if (MsiDatabaseOpenViewW(db, query, &view) == ERROR_SUCCESS) {
            if (MsiViewExecute(view, 0) == ERROR_SUCCESS) {
                while (MsiViewFetch(view, &row) == ERROR_SUCCESS) {
                    wchar_t file[512], component[64];
                    DWORD n = 512, m = 64;
                    if (MsiRecordGetStringW(row, 1, file, &n) == ERROR_SUCCESS &&
                        QString::fromWCharArray(file).section('|', -1).compare("OpenConverter.exe", Qt::CaseInsensitive) == 0 &&
                        MsiRecordGetStringW(row, 2, component, &m) == ERROR_SUCCESS && m > 0)
                        path = ComponentPath(product, component);
                    MsiCloseHandle(row);
                    if (!path.isEmpty())
                        break;
                }
            }
            MsiCloseHandle(view);
        }
        MsiCloseHandle(db);
        return path;
    }

    QString FindExecutable(const wchar_t *product) {
        QString path = FromDatabase(product);
        if (QFileInfo(path).fileName().compare("OpenConverter.exe", Qt::CaseInsensitive) == 0)
            return path;
        if (MsiEnumComponentsW) {
            wchar_t component[39];
            for (DWORD i = 0; MsiEnumComponentsW(i, component) == ERROR_SUCCESS; ++i) {
                path = ComponentPath(product, component);
                if (QFileInfo(path).fileName().compare("OpenConverter.exe", Qt::CaseInsensitive) == 0)
                    return path;
            }
        }
        return {};
    }

public:
    Ownership Check(const QString &appExe) {
        if (!MsiEnumRelatedProductsW || !MsiGetComponentPathW)
            return Ownership::Unknown;
        const wchar_t *upgrade = L"{6F2A9C4E-1B7D-4E8A-9C3F-5D2E8A1B4C6F}";
        Ownership result = Ownership::Separate;
        for (DWORD i = 0; ; ++i) {
            wchar_t product[39];
            UINT status = MsiEnumRelatedProductsW(upgrade, 0, i, product);
            if (status == ERROR_NO_MORE_ITEMS)
                return result;
            if (status != ERROR_SUCCESS)
                return Ownership::Unknown;
            QString path = FindExecutable(product);
            if (path.isEmpty())
                result = Ownership::Unknown;
            else if (CleanWindowsPath(path) == CleanWindowsPath(appExe))
                return Ownership::Owned;
            else if (CleanWindowsPath(QFileInfo(path).absolutePath()) == CleanWindowsPath(QFileInfo(appExe).absolutePath()))
                result = Ownership::Unknown;
        }
    }
};
#endif
} // namespace

bool UpdateManager::IsSafePortableInstallDir(const QString &path) {
    const QString dir = QFileInfo(path).canonicalFilePath();
    if (dir.isEmpty() || QDir(dir).isRoot() || dir == QDir::homePath())
        return false;
    const QString tempPath = QDir::tempPath();
    const QString tempLocation = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (dir == tempPath || dir == QFileInfo(tempPath).canonicalFilePath() ||
        dir == QFileInfo(tempLocation).canonicalFilePath())
        return false;
#ifdef Q_OS_WIN
    for (const char *key : {"SystemRoot", "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432"}) {
        QString root = qEnvironmentVariable(key);
        if (!root.isEmpty() && (CleanWindowsPath(dir) + "/").startsWith(CleanWindowsPath(root) + "/"))
            return false;
    }
    for (auto location : {QStandardPaths::DesktopLocation, QStandardPaths::DownloadLocation})
        if (CleanWindowsPath(dir) == CleanWindowsPath(QStandardPaths::writableLocation(location)))
            return false;
    return true;
#else
    const QStringList excluded{"/usr", "/usr/bin", "/usr/local", "/usr/local/bin", "/bin",
                               "/sbin", "/usr/sbin", "/opt"};
    return !excluded.contains(dir) &&
           (QFileInfo(dir + "/run.sh").isFile() || QFileInfo(dir + "/lib").isDir());
#endif
}

PlatformInfo UpdateManager::DetectCurrentPlatform() {
    PlatformInfo p;
    p.arch = QSysInfo::buildCpuArchitecture();
    if (p.arch == "arm64")
        p.arch = "aarch64";
    p.launchPath = QDir::cleanPath(QCoreApplication::applicationFilePath());
    p.appPath = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    p.os = "macos";
    p.installType = InstallType::MacOSAppBundle;
    char path[PATH_MAX], resolved[PATH_MAX];
    uint32_t length = sizeof(path);
    if (_NSGetExecutablePath(path, &length) == 0 && realpath(path, resolved))
        p.launchPath = QFile::decodeName(resolved);
    int end = p.launchPath.lastIndexOf(".app/Contents/MacOS/");
    p.appPath = end < 0 ? QString() : p.launchPath.left(end + 4);
    p.canAutoInstall = !p.appPath.isEmpty() && !p.appPath.startsWith("/Volumes/") &&
                       !p.appPath.startsWith("/private/var/folders/") &&
                       !p.appPath.contains("/AppTranslocation/") && CanWrite(QFileInfo(p.appPath).absolutePath());
    if (!p.canAutoInstall)
        p.autoInstallBlockedReason = QT_TR_NOOP("Open the disk image and drag OpenConverter to a writable Applications folder.");
#elif defined(Q_OS_WIN)
    p.os = "windows";
    for (HKEY hive : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        if (MatchesInno(hive, p.appPath)) {
            p.installType = InstallType::WindowsInnoSetup;
            p.isPerMachineInstall = hive == HKEY_LOCAL_MACHINE;
            p.canAutoInstall = true;
            return p;
        }
    }
    Ownership ownership = MsiLookup().Check(p.launchPath);
    if (ownership != Ownership::Separate) {
        p.installType = InstallType::WindowsMsi;
        p.canAutoInstall = ownership == Ownership::Owned;
        if (!p.canAutoInstall)
            p.autoInstallBlockedReason = QT_TR_NOOP("Windows Installer ownership is uncertain. Run the MSI manually.");
        return p;
    }
    p.installType = InstallType::WindowsPortableZip;
    p.canAutoInstall = IsSafePortableInstallDir(p.appPath) && CanWrite(p.appPath);
#elif defined(Q_OS_LINUX)
    p.os = "linux";
    if (qEnvironmentVariableIsSet("LINGLONG_APPID") || p.launchPath.startsWith("/opt/apps/io.github.openconverterlab/")) {
        p.installType = InstallType::LinuxLinglong;
        p.autoInstallBlockedReason = QT_TR_NOOP("Use Linglong to install the downloaded layer.");
        return p;
    }
    p.installType = InstallType::LinuxPortableTarball;
    p.canAutoInstall = IsSafePortableInstallDir(p.appPath) && CanWrite(p.appPath) &&
                       !QStandardPaths::findExecutable("tar").isEmpty();
#endif
    if (!p.canAutoInstall && p.autoInstallBlockedReason.isEmpty())
        p.autoInstallBlockedReason = QT_TR_NOOP("Extract the package manually into a dedicated, writable folder.");
    return p;
}

UpdateManager::UpdateManager(const QString &path, QObject *parent)
    : QObject(parent), settingsPath(path),
      instancesDir(QFileInfo(path).absolutePath() + "/instances"), tempDir(QDir::tempPath()) {
    ReloadSettings();
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, this, [this] { Fail(ErrorCode::Timeout); });
}

UpdateManager::~UpdateManager() {
    StopRequest();
    DiscardPartial();
}

void UpdateManager::ReloadSettings() {
    QSettings settings(settingsPath, QSettings::IniFormat);
    autoCheckEnabled = settings.value("updates/autoCheckEnabled", true).toBool();
    lastCheckTimestamp = settings.value("updates/lastCheckTimestamp", 0).toLongLong();
    skippedVersion = settings.value("updates/skippedVersion").toString();
}

void UpdateManager::SetAutoCheckEnabled(bool enabled) {
    autoCheckEnabled = enabled;
    QSettings(settingsPath, QSettings::IniFormat).setValue("updates/autoCheckEnabled", enabled);
}

void UpdateManager::SkipVersion() {
    if (state != State::UpdateAvailable)
        return;
    skippedVersion = release.version;
    QSettings(settingsPath, QSettings::IniFormat).setValue("updates/skippedVersion", skippedVersion);
    SetState(State::Idle);
}

bool UpdateManager::AcquireInstanceLock() {
    if (instanceLock)
        return true;
    if (!QDir().mkpath(instancesDir))
        return false;
    const qint64 myPid = QCoreApplication::applicationPid();
    auto lock = std::make_unique<QLockFile>(instancesDir + "/" + QString::number(myPid) + ".lock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) {
        // A previous process may have crashed before the OS reused its PID.
        qint64 pid;
        QString host, app;
        if (!lock->getLockInfo(&pid, &host, &app) || pid != myPid ||
            !lock->removeStaleLockFile() || !lock->tryLock(0))
            return false;
    }
    instanceLock = std::move(lock);
    return true;
}

void UpdateManager::ReleaseInstanceLock() {
    instanceLock.reset();
}

bool UpdateManager::HasOtherRunningInstances() const {
    QDir dir(instancesDir);
    const auto files = dir.entryList(QStringList{"*.lock"}, QDir::Files);
    const QString own = QString::number(QCoreApplication::applicationPid()) + ".lock";
    for (const QString &file : files) {
        if (file == own)
            continue;
        QLockFile lock(dir.filePath(file));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            return true;
        lock.unlock();
    }
    return false;
}

QString UpdateManager::GetUpdateErrorFilePath() const {
    return QFileInfo(settingsPath).absolutePath() + "/update_error.txt";
}

QString UpdateManager::ConsumePendingUpdateError() {
    QFile file(GetUpdateErrorFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QString message = QString::fromUtf8(file.readAll()).trimmed();
    file.remove();
    return message;
}

void UpdateManager::SetState(State next) {
    state = next;
    emit StateChanged();
}

void UpdateManager::StopRequest() {
    timeout.stop();
    if (reply) {
        reply->disconnect(this);
        if (!reply->isFinished())
            reply->abort();
        reply->deleteLater();
        reply = nullptr;
    }
}

void UpdateManager::StopVerification() {
    if (!verificationThread)
        return;
    *verificationCancelled = true;
    // Windows requires the worker's file handle to close before removal or reuse.
    verificationThread->wait();
    verificationThread = nullptr;
    verificationCancelled.reset();
}

void UpdateManager::DiscardPartial() {
    StopVerification();
    if (partial.isOpen())
        partial.close();
    if (packageLock && !partial.fileName().isEmpty())
        partial.remove();
    packageLock.reset();
}

void UpdateManager::Fail(ErrorCode code, const QString &detail) {
    const bool download = state == State::Downloading || state == State::Verifying;
    StopRequest();
    if (download)
        DiscardPartial();
    errorCode = code;
    errorDetail = detail;
    SetState(State::Error);
    if (download && !downloadCancelled)
        emit DownloadFailed();
}

void UpdateManager::CheckForUpdates(bool manual) {
    if (state == State::Checking) {
        if (manual && !currentCheckIsManual) {
            currentCheckIsManual = true;
            emit CheckStarted(true);
        }
        return;
    }
    if (state == State::Downloading || state == State::Verifying ||
        state == State::Installing || state == State::ReadyToInstall)
        return;
    if (!manual && (!autoCheckEnabled || state != State::Idle ||
                    QDateTime::currentSecsSinceEpoch() - lastCheckTimestamp < 86400))
        return;

    currentCheckIsManual = manual;
    ++checkGeneration;
    release = {};
    finalPath.clear();
    packageLock.reset();
    errorCode = ErrorCode::NoError;
    errorDetail.clear();
    SetState(State::Checking);
    emit CheckStarted(manual);
    if (state == State::Checking)
        Request(endpoint, false);
}

void UpdateManager::CancelCheck() {
    if (state == State::Checking) {
        ++checkGeneration;
        StopRequest();
        SetState(State::Idle);
    }
}

void UpdateManager::Request(const QUrl &url, bool download) {
    if (!IsAllowedUrl(url))
        return Fail(ErrorCode::InvalidUrl);
#ifdef QT_NO_SSL
    if (url.scheme() == "https")
#else
    if (url.scheme() == "https" && !QSslSocket::supportsSsl())
#endif
        return Fail(ErrorCode::NoTls);

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("User-Agent", "OpenConverter/" OC_VERSION);
    if (!download) {
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    }
    reply = network.get(request);
    timeout.start(download ? 30000 : 15000);
    if (download) {
        reply->setReadBufferSize(1024 * 1024);
        connect(reply, &QNetworkReply::readyRead, this, &UpdateManager::ReadChunk);
        connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 count, qint64 total) {
            timeout.start();
            emit DownloadProgress(count, total);
        });
    }
    connect(reply, &QNetworkReply::finished, this, &UpdateManager::FinishRequest);
}

void UpdateManager::ReadChunk() {
    timeout.start();
    while (reply->bytesAvailable() > 0) {
        QByteArray data = reply->read(256 * 1024);
        if (data.isEmpty())
            return Fail(ErrorCode::Network, reply->errorString());
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
            continue;
        if (partial.write(data) != data.size())
            return Fail(ErrorCode::FileError, partial.errorString());
    }
}

void UpdateManager::FinishRequest() {
    int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 403 && reply->rawHeader("X-RateLimit-Remaining") == "0")
        return Fail(ErrorCode::RateLimit);
    if (status && status != 200)
        return Fail(ErrorCode::HttpError, QString::number(status));
    if (reply->error() != QNetworkReply::NoError)
        return Fail(ErrorCode::Network, reply->errorString());
    if (status != 200 || !IsAllowedUrl(reply->url()))
        return Fail(ErrorCode::InvalidUrl);

    if (state == State::Checking) {
        QByteArray data = reply->readAll();
        StopRequest();
        if (!ParseRelease(data, release))
            return Fail(ErrorCode::InvalidRelease);
        lastCheckTimestamp = QDateTime::currentSecsSinceEpoch();
        QSettings(settingsPath, QSettings::IniFormat).setValue("updates/lastCheckTimestamp", lastCheckTimestamp);
        auto version = ParseVersion(release.version);
        if (release.isDraft || release.isPrerelease || !version.prerelease.isEmpty() ||
            CompareVersions(version, ParseVersion(OC_VERSION)) <= 0)
            return SetState(State::AlreadyCurrent);
        if (!currentCheckIsManual && release.version == skippedVersion)
            return SetState(State::Idle);

        if (!platform.os.isEmpty())
            return FinishCheck();

        // MSI enumeration may be slow. Stay in Checking until ownership is known.
        auto result = std::make_shared<PlatformInfo>();
        auto worker = QThread::create([result] { *result = DetectCurrentPlatform(); });
        connect(worker, &QThread::finished, this, [this, result, generation = checkGeneration] {
            if (generation == checkGeneration && state == State::Checking) {
                platform = *result;
                FinishCheck();
            }
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    ReadChunk();
    if (!reply)
        return;
    StopRequest();
    if (!partial.flush())
        return Fail(ErrorCode::FileError, partial.errorString());
    partial.close();
    if (release.selectedAsset.size > 0 && partial.size() != release.selectedAsset.size)
        return Fail(ErrorCode::SizeMismatch);
    VerifyDownload();
}

void UpdateManager::FinishCheck() {
    release.selectedAsset = SelectAssetForPlatform(release, platform);
    SetState(State::UpdateAvailable);
    emit UpdateAvailable(currentCheckIsManual);
}

void UpdateManager::DownloadUpdate() {
    const auto &asset = release.selectedAsset;
    if (state != State::UpdateAvailable || asset.name.isEmpty())
        return;

    StopVerification();
    downloadCancelled = false;
    SetState(State::Downloading);
    if (downloadCancelled)
        return;
    // Only parsed numeric versions and allowlisted package basenames reach this path.
    const QString root = tempDir + "/OpenConverter-Update";
    QString version = release.version;
    version.replace(QRegularExpression("[^a-zA-Z0-9.-]"), "_");
    const QString dir = root + "/" + version;
    for (const auto &path : {root, dir}) {
        if (!QDir().mkpath(path) || QFileInfo(path).isSymLink())
            return Fail(ErrorCode::FileError, path);
#ifdef Q_OS_LINUX
        if (QFileInfo(path).ownerId() != geteuid() ||
            !QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return Fail(ErrorCode::FileError, path);
#endif
    }
    finalPath = dir + "/" + asset.name;
    auto lock = std::make_unique<QLockFile>(finalPath + ".lock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0))
        return Fail(ErrorCode::FileError, finalPath);
    packageLock = std::move(lock);
    partial.setFileName(finalPath + ".part");
    partial.remove();
    if (!partial.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return Fail(ErrorCode::FileError, partial.errorString());
    Request(asset.downloadUrl, true);
}

void UpdateManager::CancelDownload() {
    if (state != State::Downloading && state != State::Verifying)
        return;
    downloadCancelled = true;
    StopRequest();
    DiscardPartial();
    SetState(State::UpdateAvailable);
    emit DownloadCancelled();
}

void UpdateManager::VerifyDownload() {
    if (release.selectedAsset.sha256.isEmpty())
        return PublishDownload();
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    verificationCancelled = cancelled;
    auto result = std::make_shared<QByteArray>();
    auto worker = QThread::create([path = partial.fileName(), cancelled, result] {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file.atEnd() && !cancelled->load()) {
            const auto block = file.read(64 * 1024);
            if (block.isEmpty())
                return;
            hash.addData(block);
        }
        if (!cancelled->load())
            *result = hash.result().toHex();
    });
    QPointer<UpdateManager> self(this);
    connect(worker, &QThread::finished, this, [self, cancelled, result] {
        if (!self || cancelled->load())
            return;
        self->verificationThread = nullptr;
        self->verificationCancelled.reset();
        if (result->isEmpty())
            return self->Fail(ErrorCode::FileError);
        if (*result != self->release.selectedAsset.sha256.toLatin1())
            return self->Fail(ErrorCode::DigestMismatch);
        self->PublishDownload();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    verificationThread = worker;
    // A StateChanged handler may synchronously cancel and restart the download.
    worker->start();
    SetState(State::Verifying);
}

void UpdateManager::PublishDownload() {
    if ((QFile::exists(finalPath) && !QFile::remove(finalPath)) ||
        !QFile::rename(partial.fileName(), finalPath))
        return Fail(ErrorCode::FileError, finalPath);
    SetState(State::ReadyToInstall);
    emit DownloadFinished();
}

QByteArray UpdateManager::BuildMacOSUpdaterScript() {
    return R"SH(#!/bin/sh
umask 022
DMG_PATH=$2
TARGET_APP=$3
ERROR_FILE=$4
TARGET_DIR=$(dirname "$TARGET_APP")
STAGE_DIR=
BACKUP_APP=$TARGET_DIR/.OpenConverter.app.old.$$
MOUNT_DIR=
mounted=0

cleanup() {
    if [ "$mounted" = 1 ]; then
        hdiutil detach "$MOUNT_DIR" || hdiutil detach -force "$MOUNT_DIR"
    fi
    [ -z "$MOUNT_DIR" ] || rmdir "$MOUNT_DIR" 2>/dev/null
    [ -z "$STAGE_DIR" ] || rm -rf "$STAGE_DIR"
    rm -f "$DMG_PATH" "$0"
}
relaunch() {
    [ "$OC_UPDATER_SKIP_RELAUNCH" = 1 ] && return
    open -n "$TARGET_APP" || {
        "$TARGET_APP/Contents/MacOS/OpenConverter" >/dev/null 2>&1 &
    }
}
fail() {
    printf '%s\n' "$1" > "$ERROR_FILE"
    cleanup
    trap - EXIT
    relaunch
    exit 1
}

trap cleanup EXIT
i=0
while kill -0 "$1" 2>/dev/null; do
    if [ "$i" -ge 30 ]; then
        echo "OpenConverter did not exit within 30 seconds." > "$ERROR_FILE"
        exit 1
    fi
    sleep 1
    i=$((i+1))
done

MOUNT_DIR=$(mktemp -d) || fail "Cannot create mount directory."
hdiutil attach -nobrowse -readonly -mountpoint "$MOUNT_DIR" "$DMG_PATH" </dev/null ||
    fail "Cannot mount disk image."
mounted=1
[ -d "$MOUNT_DIR/OpenConverter.app" ] || fail "OpenConverter.app is missing from the disk image."
[ -f "$MOUNT_DIR/OpenConverter.app/Contents/MacOS/OpenConverter" ] ||
    fail "The disk image contains an incomplete application."
[ ! -e "$BACKUP_APP" ] && [ ! -L "$BACKUP_APP" ] || fail "Backup already exists."
STAGE_DIR=$(mktemp -d "$TARGET_DIR/.oc-update-stage.XXXXXX") || fail "Cannot create staging directory."
STAGED_APP=$STAGE_DIR/OpenConverter.app
ditto "$MOUNT_DIR/OpenConverter.app" "$STAGED_APP" || fail "Cannot copy application."
xattr -dr com.apple.quarantine "$STAGED_APP" 2>/dev/null || true
mv "$TARGET_APP" "$BACKUP_APP" || fail "Cannot back up OpenConverter."
if ! mv "$STAGED_APP" "$TARGET_APP"; then
    mv "$BACKUP_APP" "$TARGET_APP" || fail "Restore OpenConverter manually from $BACKUP_APP"
    fail "Cannot replace OpenConverter."
fi
rm -rf "$BACKUP_APP"
cleanup
trap - EXIT
relaunch
exit 0
)SH";
}

QByteArray UpdateManager::BuildLinuxUpdaterScript() {
    return R"SH(#!/bin/sh
umask 022
TAR_PATH=$2
INSTALL_DIR=$3
ERROR_FILE=$4
STAGE_DIR=
BACKUP_DIR=
keep=0

cleanup() {
    [ -z "$STAGE_DIR" ] || rm -rf "$STAGE_DIR"
    if [ -n "$BACKUP_DIR" ] && [ "$keep" = 0 ]; then
        rm -rf "$BACKUP_DIR"
    fi
    rm -f "$TAR_PATH" "$0"
}
relaunch() {
    [ "$OC_UPDATER_SKIP_RELAUNCH" = 1 ] && return
    cd "$INSTALL_DIR" || return
    if [ -f ./run.sh ]; then
        sh ./run.sh >/dev/null 2>&1 &
    else
        ./OpenConverter >/dev/null 2>&1 &
    fi
}
fail() {
    printf '%s\n' "$1" > "$ERROR_FILE"
    if [ -n "$BACKUP_DIR" ]; then
        if [ -f "$ADDED_LIST" ]; then
            while IFS= read -r rel; do
                rm -f "$INSTALL_DIR/$rel" || keep=1
            done < "$ADDED_LIST"
        fi
        if [ -f "$SAVED_LIST" ]; then
            while IFS= read -r rel; do
                old=$BACKUP_DIR/files/$rel
                if [ -f "$old" ] || [ -L "$old" ]; then
                    rm -f "$INSTALL_DIR/$rel" && mv "$old" "$INSTALL_DIR/$rel" || keep=1
                fi
            done < "$SAVED_LIST"
        fi
        if [ "$keep" = 1 ]; then
            echo "Restore remaining files from $BACKUP_DIR" >> "$ERROR_FILE"
        fi
    fi
    cleanup
    trap - EXIT
    relaunch
    exit 1
}

# Descend only through real directories. Never follow an existing directory
# symlink out of the installation, or replace a directory with a file.
overlay() {
    for src in "$1"/* "$1"/.[!.]* "$1"/..?*; do
        [ -e "$src" ] || [ -L "$src" ] || continue
        rel=${src#"$PAYLOAD_DIR"/}
        case "$rel" in
            *'
'*|.oc-update-*) return 1 ;;
        esac
        dst=$INSTALL_DIR/$rel
        if [ -d "$src" ] && [ ! -L "$src" ]; then
            [ ! -L "$dst" ] && mkdir -p "$dst" "$BACKUP_DIR/files/$rel" || return 1
            overlay "$src" || return 1
        else
            [ -f "$src" ] || [ -L "$src" ] || return 1
            if [ -L "$dst" ] || [ -f "$dst" ]; then
                printf '%s\n' "$rel" >> "$SAVED_LIST" || return 1
                mv "$dst" "$BACKUP_DIR/files/$rel" || return 1
            elif [ -e "$dst" ]; then
                return 1
            else
                printf '%s\n' "$rel" >> "$ADDED_LIST" || return 1
            fi
            mv "$src" "$dst" || return 1
        fi
    done
}

trap cleanup EXIT
i=0
while kill -0 "$1" 2>/dev/null; do
    if [ "$i" -ge 30 ]; then
        echo "OpenConverter did not exit within 30 seconds." > "$ERROR_FILE"
        exit 1
    fi
    sleep 1
    i=$((i+1))
done

STAGE_DIR=$(mktemp -d "$INSTALL_DIR/.oc-update-stage.XXXXXX") || fail "Cannot create staging directory."
# An archive's "." entry can change the extraction directory's permissions.
PAYLOAD_DIR=$STAGE_DIR/payload
mkdir "$PAYLOAD_DIR" || fail "Cannot create payload directory."
tar -xzf "$TAR_PATH" -C "$PAYLOAD_DIR" || fail "Cannot extract update."
if [ ! -f "$PAYLOAD_DIR/OpenConverter" ]; then
    for candidate in "$PAYLOAD_DIR"/*; do
        if [ ! -L "$candidate" ] && [ -f "$candidate/OpenConverter" ]; then
            PAYLOAD_DIR=$candidate
            break
        fi
    done
fi
[ -f "$PAYLOAD_DIR/OpenConverter" ] && [ ! -L "$PAYLOAD_DIR/OpenConverter" ] ||
    fail "OpenConverter is missing from the update."
BACKUP_DIR=$(mktemp -d "$INSTALL_DIR/.oc-update-backup.XXXXXX") || fail "Cannot create backup directory."
ADDED_LIST=$BACKUP_DIR/added
SAVED_LIST=$BACKUP_DIR/saved
mkdir "$BACKUP_DIR/files" || fail "Cannot create backup directory."
overlay "$PAYLOAD_DIR" || fail "Cannot install update. Restoring previous files."
cleanup
trap - EXIT
relaunch
exit 0
)SH";
}

QString UpdateManager::BuildWindowsEncodedCommand(InstallType type) {
    QByteArray script = R"PS(
$ErrorActionPreference = 'Stop'
function Report($message) {
    [IO.File]::WriteAllText($env:OC_UPDATER_ERR, [string]$message)
}
function Relaunch {
    if ($env:OC_UPDATER_SKIP_RELAUNCH -ne '1') {
        if (!(Test-Path -LiteralPath $env:OC_UPDATER_EXE -PathType Leaf)) {
            throw "OpenConverter is missing at $env:OC_UPDATER_EXE"
        }
        Start-Process -FilePath $env:OC_UPDATER_EXE -WorkingDirectory $env:OC_UPDATER_DIR -ErrorAction Stop
    }
}
$parent = Get-Process -Id $env:OC_UPDATER_PID -ErrorAction SilentlyContinue
if ($parent -and !$parent.WaitForExit(30000)) {
    Report 'OpenConverter did not exit within 30 seconds.'
    exit 1
}
try {
)PS";
    switch (type) {
    case InstallType::WindowsInnoSetup:
        script += R"PS(
    $p = Start-Process -FilePath $env:OC_UPDATER_PKG -ArgumentList @('/SP-','/SILENT','/SUPPRESSMSGBOXES','/CLOSEAPPLICATIONS','/NORESTART',$env:OC_UPDATER_SCOPE) -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "Setup failed ($($p.ExitCode))." }
)PS";
        break;
    case InstallType::WindowsMsi:
        script += R"PS(
    $installDir = $env:OC_UPDATER_DIR.TrimEnd('\')
    $p = Start-Process -FilePath 'msiexec.exe' -ArgumentList @('/i',('"' + $env:OC_UPDATER_PKG + '"'),('INSTALLFOLDER="' + $installDir + '"'),'/qb!','/norestart') -Wait -PassThru
    if ($p.ExitCode -notin 0,3010) { throw "MSI failed ($($p.ExitCode))." }
)PS";
        break;
    case InstallType::WindowsPortableZip:
        script += R"PS(
    $dir = $env:OC_UPDATER_DIR
    $stageDir = Join-Path $dir ".oc-update-stage-$pid"
    $backupDir = Join-Path $dir ".oc-update-backup-$pid"
    $addedFiles = @()
    $saved = @()
    $keep = $false
    function MoveWithRetry($src, $dst) {
        for ($i=0; ; $i++) {
            try { [IO.File]::Move($src, $dst); return }
            catch {
                if ($i -ge 5) { throw }
                Start-Sleep -Milliseconds 500
            }
        }
    }
    try {
        $stage = New-Item -ItemType Directory -Path $stageDir
        $backup = New-Item -ItemType Directory -Path $backupDir
        Expand-Archive -LiteralPath $env:OC_UPDATER_PKG -DestinationPath $stageDir -Force
        $payload = $stageDir
        if (!(Test-Path -LiteralPath (Join-Path $payload 'OpenConverter.exe') -PathType Leaf)) {
            $root = Get-ChildItem -LiteralPath $stageDir -Directory | Where-Object {
                Test-Path -LiteralPath (Join-Path $_.FullName 'OpenConverter.exe') -PathType Leaf
            } | Select-Object -First 1
            if (!$root) { throw 'OpenConverter.exe is missing from the update.' }
            $payload = $root.FullName
        }
        $files = Get-ChildItem -LiteralPath $payload -File -Recurse -Force
        foreach ($file in $files) {
            $rel = $file.FullName.Substring($payload.Length + 1)
            if ($rel -like '.oc-update-*') { throw 'Invalid update path.' }
            $dst = Join-Path $dir $rel
            $folder = [IO.Path]::GetDirectoryName($dst)
            for ($path=$folder; $path.Length -gt $dir.Length; $path=[IO.Path]::GetDirectoryName($path)) {
                if ((Test-Path -LiteralPath $path) -and
                    ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                    throw "Cannot update through a junction ($path)."
                }
            }
            [void][IO.Directory]::CreateDirectory($folder)
            if (Test-Path -LiteralPath $dst) {
                $old = Join-Path $backupDir $rel
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($old))
                MoveWithRetry $dst $old
                $saved += $rel
            } else {
                $addedFiles += $dst
            }
            MoveWithRetry $file.FullName $dst
        }
    } catch {
        $failure = $_
        foreach ($dst in $addedFiles) {
            if ([IO.File]::Exists($dst)) {
                try { [IO.File]::Delete($dst) } catch { $keep = $true }
            }
        }
        foreach ($rel in $saved) {
            try {
                $dst = Join-Path $dir $rel
                [IO.File]::Delete($dst)
                MoveWithRetry (Join-Path $backupDir $rel) $dst
            } catch { $keep = $true }
        }
        if ($keep) { throw "$failure Restore remaining files from $backupDir" }
        throw $failure
    } finally {
        if ($stage) { Remove-Item -LiteralPath $stageDir -Force -Recurse -ErrorAction SilentlyContinue }
        if ($backup -and !$keep) { Remove-Item -LiteralPath $backupDir -Force -Recurse -ErrorAction SilentlyContinue }
    }
)PS";
        break;
    default:
        return {};
    }
    script += R"PS(
} catch {
    Report $_.Exception.Message
} finally {
    Remove-Item -LiteralPath $env:OC_UPDATER_PKG -Force -ErrorAction SilentlyContinue
    try { Relaunch } catch { Report "Cannot restart OpenConverter. $($_.Exception.Message)" }
}
)PS";
    // The script is ASCII. Encode each character explicitly as UTF-16LE.
    QByteArray encoded;
    for (char ch : script) {
        encoded.append(ch);
        encoded.append('\0');
    }
    return QString::fromLatin1(encoded.toBase64());
}

QProcessEnvironment UpdateManager::WindowsEnvironment() const {
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("OC_UPDATER_PID", QString::number(QCoreApplication::applicationPid()));
    env.insert("OC_UPDATER_PKG", QDir::toNativeSeparators(finalPath));
    env.insert("OC_UPDATER_DIR", QDir::toNativeSeparators(platform.appPath));
    env.insert("OC_UPDATER_EXE", QDir::toNativeSeparators(platform.launchPath));
    env.insert("OC_UPDATER_ERR", QDir::toNativeSeparators(GetUpdateErrorFilePath()));
    env.insert("OC_UPDATER_SCOPE", platform.isPerMachineInstall ? "/ALLUSERS" : "/CURRENTUSER");
    return env;
}

bool UpdateManager::StartHelper() {
    QProcess helper;
#ifdef Q_OS_WIN
    helper.setProcessEnvironment(WindowsEnvironment());
    helper.setProgram("powershell.exe");
    helper.setArguments({"-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-EncodedCommand",
                         BuildWindowsEncodedCommand(platform.installType)});
    return helper.startDetached();
#else
    QByteArray body = platform.installType == InstallType::MacOSAppBundle ?
                      BuildMacOSUpdaterScript() : BuildLinuxUpdaterScript();
    QTemporaryFile script(QFileInfo(finalPath).absolutePath() + "/install-XXXXXX.sh");
    if (!script.open() || !script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) ||
        script.write(body) != body.size() || !script.flush())
        return false;
    script.close();
    helper.setProgram("/bin/sh");
    helper.setArguments({script.fileName(), QString::number(QCoreApplication::applicationPid()),
                         finalPath, platform.appPath, GetUpdateErrorFilePath()});
    if (!helper.startDetached())
        return false;
    script.setAutoRemove(false);
    return true;
#endif
}

void UpdateManager::InstallDownloadedUpdate() {
    if (state != State::ReadyToInstall || !platform.canAutoInstall)
        return;
    if (!AcquireInstanceLock() || HasOtherRunningInstances() || !QFileInfo(finalPath).isFile() || !StartHelper())
        return Fail(ErrorCode::HelperFailed);
    SetState(State::Installing);
    emit InstallStarted();
}
