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

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

using State = UpdateManager::State;
using ErrorCode = UpdateManager::ErrorCode;
using Type = InstallType;

namespace {
const QString package = "OpenConverter_win64.zip";
const QByteArray payload(300000, 'x');

#ifdef Q_OS_UNIX
const auto fileMode = QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                      QFileDevice::ReadGroup | QFileDevice::ReadOther;
const auto executableMode = fileMode | QFileDevice::ExeOwner | QFileDevice::ExeGroup | QFileDevice::ExeOther;
const auto modeMask = executableMode | QFileDevice::WriteGroup | QFileDevice::WriteOther;
#endif

QString Digest(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QJsonObject Release(QString url = "https://example.org/file") {
    QJsonObject asset{{"name", package}, {"browser_download_url", url}, {"size", int(payload.size())},
                      {"digest", "sha256:" + Digest(payload).toUpper()}};
    return {{"tag_name", "v99.2.1"}, {"name", "Release 99"}, {"body", "# Changes"},
            {"html_url", "https://github.com/OpenConverterLab/OpenConverter/releases/tag/v99.2.1"},
            {"draft", false}, {"prerelease", false}, {"published_at", "2026-10-10T00:00:00Z"},
            {"assets", QJsonArray{asset}}};
}

class MockServer : public QTcpServer {
public:
    QJsonObject metadata;
    QByteArray headers;
    QByteArray status = "200 OK";
    bool stall = false;
    int requests = 0;

    MockServer() {
        connect(this, &QTcpServer::newConnection, this, [this] {
            auto socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
                if (!socket->peek(65536).contains("\r\n\r\n"))
                    return;
                const QByteArray request = socket->readAll();
                ++requests;
                // Each socket serves one request, including the redirect response.
                if (request.startsWith("GET /asset ")) {
                    socket->write("HTTP/1.1 302 Found\r\nConnection: close\r\nLocation: /file\r\nContent-Length: 0\r\n\r\n");
                } else if (request.startsWith("GET /file ")) {
                    socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                                  QByteArray::number(payload.size()) + "\r\n\r\n");
                    socket->write(payload.left(100000));
                    if (stall)
                        return;
                    socket->write(payload.mid(100000));
                } else {
                    headers = request;
                    socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\n\r\n" +
                                  QJsonDocument(metadata).toJson());
                }
                socket->disconnectFromHost();
            });
        });
        if (listen(QHostAddress::LocalHost))
            metadata = Release(Url("/asset"));
    }

    QString Url(const QString &path) const {
        return QString("http://127.0.0.1:%1").arg(serverPort()) + path;
    }
};

bool Write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) &&
           file.write(data) == data.size();
}

QByteArray Read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
} // namespace

class UpdateManagerTest : public QObject {
    Q_OBJECT

    QTemporaryDir dir;
    MockServer server;
    std::unique_ptr<UpdateManager> manager;
    QString root;

    void Configure(UpdateManager &updater) {
        updater.allowInsecureLoopbackForTesting = true;
        updater.endpoint = QUrl(server.Url("/latest"));
        updater.platform = {"windows", "x86_64", Type::WindowsPortableZip};
        updater.tempDir = root;
    }

private slots:
    void init() {
        QVERIFY(dir.isValid());
        QVERIFY(server.isListening());
        root = dir.path() + "/" + QTest::currentTestFunction() + "-" + QString::fromLatin1(QTest::currentDataTag());
        QVERIFY(QDir().mkpath(root));
        server.requests = 0;
        server.stall = false;
        server.status = "200 OK";
        server.metadata = Release(server.Url("/asset"));
        manager = std::make_unique<UpdateManager>(root + "/settings.ini");
        Configure(*manager);
    }

    void cleanup() {
        manager.reset();
    }

    void versions() {
        auto parse = UpdateManager::ParseVersion;
        auto compare = UpdateManager::CompareVersions;
        auto version = parse("V11.20.13.42-rc.2+metadata");
        QVERIFY(version.valid && version.hasBuild);
        QCOMPARE(version.major, 11);
        QCOMPARE(version.minor, 20);
        QCOMPARE(version.patch, 13);
        QCOMPARE(version.build, 42);
        QCOMPARE(version.prerelease, QString("rc.2"));
        QVERIFY(parse("v1.0").valid);
        QCOMPARE(compare(parse("1.0"), parse("1.0.0+abc")), 0);
        QVERIFY(compare(parse("1.10"), parse("1.9.99")) > 0);
        QVERIFY(compare(parse("1.0.0.1"), parse("1.0.0")) > 0);
        QVERIFY(compare(parse("1.0"), parse("1.0-rc")) > 0);
        QVERIFY(compare(parse("1.0-rc.2"), parse("1.0-rc.10")) < 0);
        QVERIFY(compare(parse("1.0-1"), parse("1.0-alpha")) < 0);
        QVERIFY(compare(parse("1.0-alpha"), parse("1.0-alpha.1")) < 0);
        QVERIFY(compare(parse("1.0-beta"), parse("1.0-alpha")) > 0);
        for (const char *bad : {"", "1", "v.1", "1.x", "1..2", "1.2.", "1.2.3.4.5", "1.2-",
                                "1.2-rc..4", "1.2+", "999999999999.1", "1.2/../"})
            QVERIFY2(!parse(bad).valid, bad);
    }

    void json() {
        auto json = Release();
        ReleaseInfo info;
        auto parse = [this, &json, &info] { return manager->ParseRelease(QJsonDocument(json).toJson(), info); };
        QVERIFY(parse());
        QCOMPARE(info.version, QString("99.2.1"));
        QCOMPARE(info.releaseNotes, QString("# Changes"));
        QCOMPARE(info.assets.size(), 1);
        QCOMPARE(info.assets.first().sha256, Digest(payload));
        QCOMPARE(info.assets.first().size, qint64(payload.size()));
        json["draft"] = true;
        json["prerelease"] = true;
        QVERIFY(parse() && info.isDraft && info.isPrerelease);
        for (const auto key : {"tag_name", "html_url", "assets"}) {
            json = Release();
            json.remove(key);
            QVERIFY(!parse());
        }
        QVERIFY(!manager->ParseRelease("invalid", info));
        json = Release();
        json["html_url"] = "http://example.org";
        QVERIFY(!parse());
        json = Release("http://example.org/download");
        QVERIFY(parse() && info.assets.isEmpty());
        json = Release();
        QJsonObject asset = json["assets"].toArray().first().toObject();
        asset["digest"] = "sha256:bad";
        json["assets"] = QJsonArray{asset};
        QVERIFY(parse() && info.assets.isEmpty());
    }

    void selection() {
        struct Row { PlatformInfo platform; QString name; };
        const QList<Row> rows{
            {{"macos", "aarch64", Type::MacOSAppBundle}, "OpenConverter_macOS_aarch64.dmg"},
            {{"macos", "x86_64", Type::MacOSAppBundle}, "OpenConverter_macOS_x86_64.dmg"},
            {{"windows", "x86_64", Type::WindowsInnoSetup}, "OpenConverter_win64_Setup.exe"},
            {{"windows", "x86_64", Type::WindowsMsi}, "OpenConverter_win64.msi"},
            {{"windows", "x86_64", Type::WindowsPortableZip}, package},
            {{"linux", "x86_64", Type::LinuxPortableTarball}, "OpenConverter_Linux_x86_64.tar.gz"},
            {{"linux", "aarch64", Type::LinuxPortableTarball}, "OpenConverter_Linux_aarch64.tar.gz"},
            {{"linux", "x86_64", Type::LinuxLinglong}, "io.github.openconverterlab_1_x86_64_binary.layer"},
            {{"linux", "aarch64", Type::LinuxLinglong}, "io.github.openconverterlab_1_arm64_binary.layer"}
        };
        ReleaseInfo all;
        for (const auto &row : rows)
            all.assets.append(ReleaseAsset{row.name});
        auto select = UpdateManager::SelectAssetForPlatform;
        for (int i = 0; i < rows.size(); ++i) {
            QCOMPARE(select(all, rows[i].platform).name, rows[i].name);
            ReleaseInfo partial = all;
            partial.assets.removeAt(i);
            QVERIFY(select(partial, rows[i].platform).name.isEmpty());
        }
        all.assets.prepend(ReleaseAsset{"OpenConverter_macOS_2_arm64.dmg"});
        QCOMPARE(select(all, rows[0].platform).name, rows[0].name);
        all.assets.removeAt(1);
        QCOMPARE(select(all, rows[0].platform).name, all.assets.first().name);
        QVERIFY(select(all, {"windows", "aarch64", Type::WindowsMsi}).name.isEmpty());
    }

    void https() {
        UpdateManager normal(root + "/normal.ini");
        QVERIFY(normal.IsAllowedUrl(QUrl("https://github.com/")));
        QVERIFY(!normal.IsAllowedUrl(manager->endpoint));
        QVERIFY(!normal.IsAllowedUrl(QUrl("http://localhost")));
        QVERIFY(manager->IsAllowedUrl(manager->endpoint));
        QVERIFY(manager->IsAllowedUrl(QUrl("http://localhost")));
        QVERIFY(!manager->IsAllowedUrl(QUrl("http://example.org")));
        normal.endpoint = manager->endpoint;
        normal.CheckForUpdates(true);
        QCOMPARE(normal.GetErrorCode(), ErrorCode::InvalidUrl);
    }

    void settings() {
        QVERIFY(manager->AutoCheckEnabled());
        manager->SetAutoCheckEnabled(false);
        UpdateManager second(manager->settingsPath);
        Configure(second);
        QVERIFY(!second.AutoCheckEnabled());
        second.CheckForUpdates(false);
        QCOMPARE(second.GetState(), State::Idle);
        second.CheckForUpdates(true);
        QTRY_COMPARE(second.GetState(), State::UpdateAvailable);
        second.SkipVersion();
        second.SetAutoCheckEnabled(true);
        manager->ReloadSettings();
        QVERIFY(manager->AutoCheckEnabled());
        QVERIFY(manager->lastCheckTimestamp > 0);
        manager->CheckForUpdates(false);
        QCOMPARE(manager->GetState(), State::Idle);
        QSettings settings(manager->settingsPath, QSettings::IniFormat);
        settings.setValue("updates/lastCheckTimestamp", QDateTime::currentSecsSinceEpoch() - 86401);
        manager->ReloadSettings();
        QSignalSpy available(manager.get(), &UpdateManager::UpdateAvailable);
        manager->CheckForUpdates(false);
        QCOMPARE(manager->GetState(), State::Checking);
        QTRY_COMPARE(manager->GetState(), State::Idle);
        QCOMPARE(available.count(), 0);
        manager->CheckForUpdates(true);
        QTRY_COMPARE(available.count(), 1);
        settings.clear();
        manager->ReloadSettings();
        QVERIFY(manager->AutoCheckEnabled() && manager->skippedVersion.isEmpty());
        QCOMPARE(manager->lastCheckTimestamp, qint64(0));
    }

    void promotion() {
        manager->skippedVersion = "99.2.1";
        QSignalSpy started(manager.get(), &UpdateManager::CheckStarted);
        QSignalSpy available(manager.get(), &UpdateManager::UpdateAvailable);
        manager->CheckForUpdates(false);
        manager->CheckForUpdates(true);
        manager->CheckForUpdates(true);
        QCOMPARE(started.count(), 2);
        QVERIFY(!started.first().first().toBool() && started.last().first().toBool());
        QTRY_COMPARE(available.count(), 1);
        QVERIFY(available.first().first().toBool());
        QCOMPARE(server.requests, 1);
        QVERIFY(server.headers.contains("OpenConverter/" OC_VERSION));
        QVERIFY(server.headers.contains("application/vnd.github+json"));
        QVERIFY(server.headers.contains("2022-11-28"));
    }

    void checkResults() {
        server.metadata["tag_name"] = OC_VERSION;
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetState(), State::AlreadyCurrent);
        for (auto key : {"draft", "prerelease"}) {
            server.metadata = Release();
            server.metadata[key] = true;
            manager->CheckForUpdates(true);
            QTRY_COMPARE(manager->GetState(), State::AlreadyCurrent);
        }
        server.status = "403 Forbidden\r\nX-RateLimit-Remaining: 0";
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetErrorCode(), ErrorCode::RateLimit);
        server.status = "500 Internal Server Error";
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetErrorCode(), ErrorCode::HttpError);
        QCOMPARE(manager->GetErrorDetail(), QString("500"));
    }

    void detectionAndCancellation() {
        manager->platform = {};
        manager->CheckForUpdates(false);
        QCOMPARE(manager->timeout.interval(), 15000);
        manager->CancelCheck();
        QCOMPARE(manager->GetState(), State::Idle);
        QSignalSpy available(manager.get(), &UpdateManager::UpdateAvailable);
        manager->CheckForUpdates(false);
        QTRY_COMPARE_WITH_TIMEOUT(available.count(), 1, 60000);
        QVERIFY(!available.first().first().toBool());
        QString arch = QSysInfo::buildCpuArchitecture();
        QCOMPARE(manager->GetPlatform().arch, arch == "arm64" ? QString("aarch64") : arch);
#ifdef Q_OS_MACOS
        QCOMPARE(manager->GetPlatform().installType, Type::MacOSAppBundle);
        QVERIFY(!manager->GetPlatform().canAutoInstall);
        QVERIFY(manager->GetRelease().selectedAsset.name.isEmpty());
#endif
    }

    void directorySafety() {
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(QDir::rootPath()));
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(QDir::homePath()));
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(QDir::tempPath()));
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)));
#ifdef Q_OS_WIN
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(qEnvironmentVariable("ProgramFiles")));
#else
        for (const char *path : {"/usr", "/usr/bin", "/usr/local/bin", "/bin", "/sbin", "/opt"})
            QVERIFY(!UpdateManager::IsSafePortableInstallDir(path));
        QVERIFY(!UpdateManager::IsSafePortableInstallDir(root));
        QVERIFY(Write(root + "/run.sh", "test"));
        QVERIFY(UpdateManager::IsSafePortableInstallDir(root));
#endif
    }

    void inactivityTimeout() {
        server.stall = true;
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetState(), State::UpdateAvailable);
        manager->DownloadUpdate();
        QTRY_VERIFY(manager->partial.pos() > 0);
        QCOMPARE(manager->timeout.interval(), 30000);
        manager->timeout.start(10);
        QTRY_COMPARE(manager->GetErrorCode(), ErrorCode::Timeout);
        QVERIFY(!QFile::exists(manager->GetDownloadedPath() + ".part"));
    }

    void download_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"valid", "missing", "size", "tampered", "cancel", "verifyCancel"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void download() {
        QFETCH(QString, mode);
        auto asset = server.metadata["assets"].toArray().first().toObject();
        if (mode == "missing")
            asset.remove("digest");
        if (mode == "size")
            asset["size"] = 100;
        if (mode == "tampered")
            asset["digest"] = "sha256:" + Digest("original");
        server.metadata["assets"] = QJsonArray{asset};
        server.stall = mode == "cancel";
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetState(), State::UpdateAvailable);
        QSignalSpy finished(manager.get(), &UpdateManager::DownloadFinished);
        QSignalSpy failed(manager.get(), &UpdateManager::DownloadFailed);
        QSignalSpy cancelled(manager.get(), &UpdateManager::DownloadCancelled);
        QSignalSpy progress(manager.get(), &UpdateManager::DownloadProgress);
        bool verifying = false;
        connect(manager.get(), &UpdateManager::StateChanged, manager.get(), [this, mode, &verifying] {
            if (manager->GetState() == State::Verifying) {
                verifying = true;
                if (mode == "verifyCancel")
                    manager->CancelDownload();
            }
        });
        manager->DownloadUpdate();
        QString finalPath = manager->GetDownloadedPath();
        if (server.stall) {
            QTRY_VERIFY(manager->partial.pos() > 0);
            manager->CancelDownload();
        }
        QTRY_COMPARE(finished.count() + failed.count() + cancelled.count(), 1);
        QCOMPARE(server.requests, 3);
        QVERIFY(!QFile::exists(finalPath + ".part"));
        if (mode == "cancel" || mode == "verifyCancel") {
            QCOMPARE(cancelled.count(), 1);
            QCOMPARE(failed.count(), 0);
            QCOMPARE(manager->GetState(), State::UpdateAvailable);
        } else if (mode == "size" || mode == "tampered") {
            QCOMPARE(failed.count(), 1);
            QCOMPARE(manager->GetErrorCode(), mode == "size" ? ErrorCode::SizeMismatch : ErrorCode::DigestMismatch);
        } else {
            QCOMPARE(finished.count(), 1);
            QVERIFY(!progress.isEmpty());
            QCOMPARE(verifying, mode == "valid");
            QCOMPARE(manager->GetState(), State::ReadyToInstall);
            QCOMPARE(Read(finalPath), payload);
        }
    }

    void immediateRetryAfterVerificationCancel() {
        manager->CheckForUpdates(true);
        QTRY_COMPARE(manager->GetState(), State::UpdateAvailable);
        QSignalSpy finished(manager.get(), &UpdateManager::DownloadFinished);
        QSignalSpy failed(manager.get(), &UpdateManager::DownloadFailed);
        QSignalSpy cancelled(manager.get(), &UpdateManager::DownloadCancelled);
        int verifications = 0;
        connect(manager.get(), &UpdateManager::StateChanged, manager.get(), [this, &verifications] {
            if (manager->GetState() != State::Verifying)
                return;
            ++verifications;
            if (verifications != 1)
                return;
            auto worker = manager->verificationThread;
            QVERIFY(worker);
            manager->CancelDownload();
            QVERIFY(worker->isFinished());
            QVERIFY(!QFile::exists(manager->GetDownloadedPath() + ".part"));
            manager->DownloadUpdate();
            QCOMPARE(manager->GetState(), State::Downloading);
        });
        manager->DownloadUpdate();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(verifications, 2);
        QCOMPARE(cancelled.count(), 1);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(server.requests, 5);
        QCOMPARE(manager->GetState(), State::ReadyToInstall);
        QCOMPARE(Read(manager->GetDownloadedPath()), payload);
        QVERIFY(!QFile::exists(manager->GetDownloadedPath() + ".part"));
    }

    void reusedPidLock() {
        const QString path = root + "/instances/" + QString::number(QCoreApplication::applicationPid()) + ".lock";
        // Recreate the lock's actual Qt metadata without a live file handle.
        QVERIFY(manager->AcquireInstanceLock());
        const QByteArray metadata = Read(path);
        QVERIFY(!metadata.isEmpty());
        manager->ReleaseInstanceLock();
        QVERIFY(Write(path, metadata));
        QLockFile probe(path);
        probe.setStaleLockTime(0);
        QVERIFY(!probe.tryLock(0));
        QCOMPARE(probe.error(), QLockFile::LockFailedError);
        QVERIFY(manager->AcquireInstanceLock());
        QVERIFY(manager->instanceLock->isLocked());
        QVERIFY(!probe.tryLock(0));
        manager->ReleaseInstanceLock();
        QVERIFY(!QFile::exists(path));
    }

    void instances() {
        QVERIFY(manager->AcquireInstanceLock());
        QVERIFY(!manager->HasOtherRunningInstances());
        QString path = root + "/instances/other.lock";
        QLockFile live(path);
        live.setStaleLockTime(0);
        QVERIFY(live.tryLock(0));
        QVERIFY(manager->HasOtherRunningInstances());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-120), QFileDevice::FileModificationTime));
        file.close();
        QVERIFY(QFileInfo(path).lastModified().secsTo(QDateTime::currentDateTime()) > 100);
        QVERIFY(manager->HasOtherRunningInstances());
        QVERIFY(QFile::exists(path));
        live.unlock();
        QVERIFY(Write(path, "2147483646\nOpenConverter\n" + QSysInfo::machineHostName().toUtf8() + "\n"));
        QVERIFY(!manager->HasOtherRunningInstances());
        QVERIFY(!QFile::exists(path));
        manager->ReleaseInstanceLock();
        QVERIFY(QDir(root + "/instances").entryList({"*.lock"}, QDir::Files).isEmpty());
    }

    void pendingError() {
        QVERIFY(Write(root + "/update_error.txt", "Install failed\n"));
        QCOMPARE(manager->ConsumePendingUpdateError(), QString("Install failed"));
        QVERIFY(!QFile::exists(manager->GetUpdateErrorFilePath()));
        QVERIFY(manager->ConsumePendingUpdateError().isEmpty());
    }

    void windowsScripts() {
        manager->finalPath = root + "/directory with spaces/OpenConverter_win64.msi";
        manager->platform.appPath = R"(D:\Custom Apps\Converter\)";
        for (bool machine : {true, false}) {
            manager->platform.isPerMachineInstall = machine;
            auto environment = manager->WindowsEnvironment();
            QCOMPARE(environment.value("OC_UPDATER_SCOPE"), machine ? QString("/ALLUSERS") : QString("/CURRENTUSER"));
            QCOMPARE(environment.value("OC_UPDATER_PKG"), QDir::toNativeSeparators(manager->finalPath));
            QCOMPARE(environment.value("OC_UPDATER_DIR"), manager->platform.appPath);
        }
        for (auto type : {Type::WindowsInnoSetup, Type::WindowsMsi, Type::WindowsPortableZip}) {
            auto encoded = UpdateManager::BuildWindowsEncodedCommand(type);
            QString command = "powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand " + encoded;
            qInfo() << "PowerShell command length" << command.size();
            QVERIFY(command.size() < 32767);
            QByteArray raw = QByteArray::fromBase64(encoded.toLatin1());
            QByteArray script;
            for (int i = 0; i < raw.size(); i += 2) {
                QCOMPARE(raw.at(i + 1), '\0');
                script.append(raw.at(i));
            }
            QVERIFY(script.contains("WaitForExit(30000)"));
            QVERIFY(script.contains("WriteAllText($env:OC_UPDATER_ERR"));
            QVERIFY(script.contains("Report $_.Exception.Message"));
            const int guard = script.indexOf("if (!(Test-Path -LiteralPath $env:OC_UPDATER_EXE -PathType Leaf))");
            const int launch = script.indexOf("Start-Process -FilePath $env:OC_UPDATER_EXE -WorkingDirectory $env:OC_UPDATER_DIR -ErrorAction Stop");
            QVERIFY(guard >= 0 && launch > guard);
            QVERIFY(script.mid(guard, launch - guard).contains("throw \"OpenConverter is missing"));
            const int cleanup = script.lastIndexOf("} finally {");
            QVERIFY(cleanup >= 0);
            QVERIFY(script.mid(cleanup).contains("try { Relaunch } catch { Report "));
            if (type == Type::WindowsInnoSetup) {
                QVERIFY(script.contains("'/NORESTART',$env:OC_UPDATER_SCOPE"));
                QVERIFY(script.contains("/SILENT"));
            } else if (type == Type::WindowsMsi) {
                QVERIFY(script.contains(R"PS($installDir = $env:OC_UPDATER_DIR.TrimEnd('\'))PS"));
                QVERIFY(script.contains(R"PS(('/i',('"' + $env:OC_UPDATER_PKG + '"'),('INSTALLFOLDER="' + $installDir + '"'),'/qb!','/norestart'))PS"));
                QVERIFY(script.contains("0,3010"));
            } else {
                QVERIFY(script.contains("Expand-Archive -LiteralPath $env:OC_UPDATER_PKG"));
                QVERIFY(script.contains("$addedFiles") && script.contains("MoveWithRetry"));
                QVERIFY(script.contains("Start-Sleep -Milliseconds 500"));
            }
        }
    }

#ifdef Q_OS_UNIX
    void syntax() {
        for (const auto &body : {UpdateManager::BuildLinuxUpdaterScript(), UpdateManager::BuildMacOSUpdaterScript()}) {
            QVERIFY(Write(root + "/helper.sh", body));
            QCOMPARE(QProcess::execute("/bin/sh", {"-n", root + "/helper.sh"}), 0);
        }
    }

    void portable_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"nested", "flat", "corrupt", "rollback"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void portable() {
        QFETCH(QString, mode);
        QString install = root + "/install dir";
        QString source = root + "/source";
        QString folder = mode == "nested" ? source + "/OpenConverter_Linux_x86_64" : source;
        QString archive = root + "/new build.tar.gz";
        for (const auto file : {"/OpenConverter", "/run.sh", "/lib/foo.so"}) {
            QVERIFY(Write(install + file, "old"));
            QVERIFY(Write(folder + file, "new"));
        }
        QVERIFY(QFile::setPermissions(folder + "/OpenConverter", executableMode));
        QVERIFY(QFile::setPermissions(folder + "/lib/foo.so", fileMode));
        QVERIFY(Write(folder + "/new directory/plugin", "plugin"));
        QVERIFY(QFile::setPermissions(folder + "/new directory", executableMode));
        QVERIFY(Write(install + "/user_notes.txt", "personal"));
        QVERIFY(Write(folder + "/added file", "added"));
        QVERIFY(QFile::link("foo.so", folder + "/lib/link"));
        if (mode == "rollback") {
            QVERIFY(Write(folder + "/zzConflict", "file"));
            QVERIFY(Write(install + "/zzConflict/keep", "untouched"));
        }
        if (mode == "corrupt")
            QVERIFY(Write(archive, "corrupt"));
        else
            QCOMPARE(QProcess::execute("tar", {"-czf", archive, "-C", source, "."}), 0);
        bool success = mode == "nested" || mode == "flat";
        RunScript(UpdateManager::BuildLinuxUpdaterScript(), archive, install, success);
        for (const auto file : {"/OpenConverter", "/run.sh", "/lib/foo.so"})
            QCOMPARE(Read(install + file), success ? QByteArray("new") : QByteArray("old"));
        QCOMPARE(QFileInfo(install + "/lib/link").isSymLink(), success);
        QCOMPARE(QFile::exists(install + "/added file"), success);
        QCOMPARE(Read(install + "/user_notes.txt"), QByteArray("personal"));
        if (success) {
            QCOMPARE(QFile::permissions(install + "/OpenConverter") & modeMask, executableMode);
            QCOMPARE(QFile::permissions(install + "/new directory") & modeMask, executableMode);
            QCOMPARE(QFile::permissions(install + "/lib/foo.so") & modeMask, fileMode);
        }
        if (mode == "rollback")
            QCOMPARE(Read(install + "/zzConflict/keep"), QByteArray("untouched"));
        QVERIFY(QDir(install).entryList({".oc-update-*"}, QDir::Hidden | QDir::AllEntries).isEmpty());
    }

    void relaunch_data() {
        QTest::addColumn<bool>("success");
        QTest::newRow("updated launcher") << true;
        QTest::newRow("original executable") << false;
    }

    void relaunch() {
        QFETCH(bool, success);
        const QString install = root + "/portable app";
        const QString source = root + "/payload";
        const QString archive = root + "/update.tar.gz";
        const QString executable = install + "/OpenConverter";
        QVERIFY(Write(executable, "#!/bin/sh\necho old \"$#\" > arguments\n"));
        QVERIFY(QFile::setPermissions(executable, QFile::ReadOwner | QFile::ExeOwner));
        if (success) {
            QVERIFY(Write(source + "/OpenConverter", "test binary"));
            QVERIFY(Write(source + "/run.sh", "echo new \"$#\" > arguments\n"));
            QCOMPARE(QProcess::execute("tar", {"-czf", archive, "-C", source, "."}), 0);
        } else {
            QVERIFY(Write(archive, "invalid"));
        }
        RunScript(UpdateManager::BuildLinuxUpdaterScript(), archive, install, success, false);
        QTRY_COMPARE(Read(install + "/arguments").trimmed(), success ? QByteArray("new 0") : QByteArray("old 0"));
    }

#ifdef Q_OS_MACOS
    void diskImage_data() {
        QTest::addColumn<bool>("valid");
        QTest::addColumn<bool>("failSwap");
        QTest::newRow("valid bundle") << true << false;
        QTest::newRow("missing bundle") << false << false;
        QTest::newRow("restore after failed move") << true << true;
    }

    void diskImage() {
        QFETCH(bool, valid);
        QFETCH(bool, failSwap);
        const bool success = valid && !failSwap;
        QString install = root + "/My Applications/OpenConverter.app";
        QString source = root + "/disk contents";
        QString image = root + "/new build.dmg";
        QString binary = "/Contents/MacOS/OpenConverter";
        QString bundle = source + (valid ? "/OpenConverter.app" : "/Other.app");
        QVERIFY(Write(install + binary, "old"));
        QVERIFY(Write(bundle + binary, "new"));
        QVERIFY(QFile::setPermissions(bundle, executableMode));
        QVERIFY(QFile::setPermissions(bundle + binary, executableMode));
        // Record the exact relaunch request without asking Launch Services to run a fake app.
        QVERIFY(Write(root + "/tools/open", R"SH(#!/bin/sh
printf '%s\n' "$#" "$@" > "$OC_TEST_ROOT/open.log"
)SH"));
        QVERIFY(QFile::setPermissions(root + "/tools/open", executableMode));
        // Delegate real moves to mv, except for the deliberately failed second move.
        QVERIFY(Write(root + "/tools/mv", R"SH(#!/bin/sh
case "$1" in
    */.oc-update-stage.*/OpenConverter.app)
        echo install >> "$OC_TEST_ROOT/moves"
        [ ! -f "$OC_TEST_ROOT/fail-swap" ] || exit 1 ;;
    */.OpenConverter.app.old.*) echo restore >> "$OC_TEST_ROOT/moves" ;;
    */OpenConverter.app) echo backup >> "$OC_TEST_ROOT/moves" ;;
esac
exec /bin/mv "$@"
)SH"));
        QVERIFY(QFile::setPermissions(root + "/tools/mv", executableMode));
        if (failSwap)
            QVERIFY(Write(root + "/fail-swap", "1"));
        QCOMPARE(QProcess::execute("hdiutil", {"create", "-quiet", "-srcfolder", source,
                                               "-volname", "OC Test", "-format", "UDZO", image}), 0);
        RunScript(UpdateManager::BuildMacOSUpdaterScript(), image, install, success, false);
        QCOMPARE(Read(install + binary), success ? QByteArray("new") : QByteArray("old"));
        QCOMPARE(Read(root + "/open.log"), "2\n-n\n" + install.toUtf8() + "\n");
        const auto moves = Read(root + "/moves");
        if (!valid) {
            // Pre-swap validation must leave the installed bundle in place.
            QVERIFY(moves.isEmpty());
            QCOMPARE(helperError, QString("OpenConverter.app is missing from the disk image."));
        } else if (failSwap) {
            QCOMPARE(moves, QByteArray("backup\ninstall\nrestore\n"));
            QCOMPARE(helperError, QString("Cannot replace OpenConverter."));
        } else {
            QCOMPARE(moves, QByteArray("backup\ninstall\n"));
            QCOMPARE(QFile::permissions(install) & modeMask, executableMode);
            QCOMPARE(QFile::permissions(install + binary) & modeMask, executableMode);
        }
        QProcess mounts;
        mounts.start("hdiutil", QStringList{"info"});
        QVERIFY(mounts.waitForFinished());
        QCOMPARE(mounts.exitCode(), 0);
        QVERIFY(!mounts.readAllStandardOutput().contains("new build.dmg"));
        QVERIFY(QFileInfo(install).dir().entryList({".OpenConverter.app.*", ".oc-update-stage.*"},
                                                  QDir::Hidden | QDir::Dirs).isEmpty());
    }
#endif

private:
    QString helperError;

    void RunScript(const QByteArray &body, const QString &archive, const QString &target,
                   bool success, bool skipRelaunch = true) {
        QString script = root + "/update helper.sh";
        QVERIFY(Write(script, body));
        QProcess dummy;
        dummy.start("/bin/sh", {"-c", "sleep 0.1"});
        QVERIFY(dummy.waitForStarted());
        QString pid = QString::number(dummy.processId());
        QVERIFY(dummy.waitForFinished());

        auto env = QProcessEnvironment::systemEnvironment();
        if (QDir(root + "/tools").exists()) {
            env.insert("PATH", root + "/tools:" + env.value("PATH"));
            env.insert("OC_TEST_ROOT", root);
        }
        env.insert("OC_UPDATER_SKIP_RELAUNCH", skipRelaunch ? "1" : "0");
        env.insert("LC_ALL", "C");
        QProcess helper;
        helper.setProcessEnvironment(env);
        helper.setProcessChannelMode(QProcess::MergedChannels);
        helper.start("/bin/sh", {script, pid, archive, target, manager->GetUpdateErrorFilePath()});
        QVERIFY(helper.waitForFinished(90000));
        QByteArray output = helper.readAll();
        QCOMPARE(helper.exitStatus(), QProcess::NormalExit);
        QVERIFY2(helper.exitCode() == (success ? 0 : 1), output.constData());
        QVERIFY(!QFile::exists(script));
        QVERIFY(!QFile::exists(archive));
        QCOMPARE(QFile::exists(manager->GetUpdateErrorFilePath()), !success);
        helperError = manager->ConsumePendingUpdateError();
        QCOMPARE(helperError.isEmpty(), success);
    }
#endif
};

QTEST_GUILESS_MAIN(UpdateManagerTest)
#include "update_manager_test.moc"
