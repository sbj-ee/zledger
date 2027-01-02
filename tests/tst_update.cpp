#include "LinuxUpdate.hpp"
#include "Minisign.hpp"
#include "Update.hpp"
#include "Updater.hpp"

#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <sodium.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "version.hpp"
#include "update_signing_key.hpp"

using namespace zledger;

namespace {

class TestSigner {
public:
  TestSigner() {
    if (sodium_init() < 0)
      qFatal("sodium");
    crypto_sign_keypair(pk, sk);
    randombytes_buf(keyId, sizeof keyId);
  }
  ~TestSigner() { sodium_memzero(sk, sizeof sk); }

  QString publicKeyBase64() const {
    QByteArray b("Ed");
    b += QByteArray(reinterpret_cast<const char *>(keyId), 8);
    b += QByteArray(reinterpret_cast<const char *>(pk), crypto_sign_PUBLICKEYBYTES);
    return QString::fromLatin1(b.toBase64());
  }

  QByteArray sign(const QByteArray &message) const {
    unsigned char hash[crypto_generichash_BYTES_MAX];
    crypto_generichash(hash, sizeof hash, reinterpret_cast<const unsigned char *>(message.constData()),
                       static_cast<unsigned long long>(message.size()), nullptr, 0);
    unsigned char sig[crypto_sign_BYTES];
    crypto_sign_detached(sig, nullptr, hash, sizeof hash, sk);
    QByteArray line("ED");
    line += QByteArray(reinterpret_cast<const char *>(keyId), 8);
    line += QByteArray(reinterpret_cast<const char *>(sig), crypto_sign_BYTES);
    const QByteArray trusted = "timestamp:0 file:SHA256SUMS hashed";
    const QByteArray globalMsg = QByteArray(reinterpret_cast<const char *>(sig), crypto_sign_BYTES) + trusted;
    unsigned char global[crypto_sign_BYTES];
    crypto_sign_detached(global, nullptr, reinterpret_cast<const unsigned char *>(globalMsg.constData()),
                         static_cast<unsigned long long>(globalMsg.size()), sk);
    return "untrusted comment: test signature\n" + line.toBase64() + "\ntrusted comment: " + trusted + "\n" +
           QByteArray(reinterpret_cast<const char *>(global), crypto_sign_BYTES).toBase64() + "\n";
  }

private:
  unsigned char pk[crypto_sign_PUBLICKEYBYTES];
  unsigned char sk[crypto_sign_SECRETKEYBYTES];
  unsigned char keyId[8];
};

QByteArray sha256Hex(const QByteArray &data) {
  return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

class LocalServer : public QTcpServer {
public:
  QHash<QString, QByteArray> files;
  QHash<QString, QByteArray> types;

  bool start() { return listen(QHostAddress::LocalHost, 0); }
  QString url(const QString &path) const {
    return QStringLiteral("http://127.0.0.1:%1%2").arg(serverPort()).arg(path);
  }

protected:
  void incomingConnection(qintptr handle) override {
    auto *socket = new QTcpSocket(this);
    socket->setSocketDescriptor(handle);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
      const QByteArray req = socket->readAll();
      const QList<QByteArray> parts = req.split(' ');
      QString path = parts.size() > 1 ? QString::fromUtf8(parts.at(1)) : QStringLiteral("/");
      const int q = path.indexOf(QLatin1Char('?'));
      if (q >= 0)
        path.truncate(q);
      QByteArray body;
      int status = 200;
      if (files.contains(path))
        body = files.value(path);
      else
        status = 404;
      QByteArray resp = "HTTP/1.1 " + QByteArray::number(status) + (status == 200 ? " OK\r\n" : " Not Found\r\n");
      resp += "Content-Type: application/octet-stream\r\n";
      resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n";
      resp += body;
      socket->write(resp);
      socket->disconnectFromHost();
    });
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
  }
};

QJsonObject asset(const QString &name, const QString &url) {
  QJsonObject o;
  o.insert(QStringLiteral("name"), name);
  o.insert(QStringLiteral("browser_download_url"), url);
  o.insert(QStringLiteral("size"), 12);
  return o;
}

QByteArray releaseJson(const QString &version, const LocalServer &server, bool includeSums = true,
                       bool includeSig = true, const QStringList &omitPackages = {}) {
  QJsonObject root;
  root.insert(QStringLiteral("tag_name"), QStringLiteral("v") + version);
  root.insert(QStringLiteral("name"), QStringLiteral("zledger ") + version);
  root.insert(QStringLiteral("body"), QStringLiteral("Synthetic release notes."));
  root.insert(QStringLiteral("html_url"), QStringLiteral("https://github.com/sbj-ee/zledger/releases/tag/v") + version);
  root.insert(QStringLiteral("draft"), false);
  root.insert(QStringLiteral("prerelease"), false);
  QJsonArray assets;
  for (const QString &name : expectedReleasePackages(version)) {
    if (omitPackages.contains(name))
      continue;
    assets.append(asset(name, server.url(QStringLiteral("/") + name)));
  }
  if (includeSums)
    assets.append(asset(QStringLiteral("SHA256SUMS"), server.url(QStringLiteral("/SHA256SUMS"))));
  if (includeSig)
    assets.append(asset(QStringLiteral("SHA256SUMS.minisig"), server.url(QStringLiteral("/SHA256SUMS.minisig"))));
  root.insert(QStringLiteral("assets"), assets);
  return QJsonDocument(root).toJson();
}


void writeTestFile(const QString &path, const QByteArray &data = "synthetic") {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data) != data.size())
    qFatal("couldn't write test file");
}

QByteArray readTestFile(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool symlinkExists(const QString &path) {
  struct stat st {};
  return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode);
}

void ageDirectory(const QString &path) {
  const time_t old = static_cast<time_t>(QDateTime::currentSecsSinceEpoch() - 48 * 60 * 60);
  struct timespec times[2] = {{old, 0}, {old, 0}};
  if (::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, AT_SYMLINK_NOFOLLOW) != 0)
    qFatal("couldn't age test directory");
}

class FileUrlHandler : public QObject {
  Q_OBJECT
public:
  QList<QUrl> opened;
public slots:
  void open(const QUrl &url) { opened.append(url); }
};

struct FakeInstaller {
  bool available = true;
  linuxupdate::Result result{0, false, false, QStringLiteral("synthetic install output")};
  QList<linuxupdate::Command> commands;
  QByteArray installedBytes;
  int dirMode = -1;
  int fileMode = -1;
  bool dirSymlink = false;
  bool privateDuringRun = false;
  bool hold = false;
  Updater::InstallDone pending;
  QString tamper; // "change" or "symlink"
};

struct SeenDialog {
  QString name;
  QString text;
  QString title;
  bool hasDetails = false;
  QString details;
};

int modeOf(const QString &path) {
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
    return -1;
  return static_cast<int>(st.st_mode & 07777);
}

// Drives the real update dialogs and intercepts opening the downloaded package.
class UpdateSession : public QObject {
  Q_OBJECT
public:
  UpdateSession() {
    if (!sandbox.isValid())
      qFatal("couldn't create test sandbox");
    root = sandbox.filePath(QStringLiteral("tmp"));
    outside = sandbox.filePath(QStringLiteral("outside"));
    const QString config = sandbox.filePath(QStringLiteral("config"));
    QDir().mkpath(root);
    QDir().mkpath(outside);
    QDir().mkpath(config);
    oldConfig = qgetenv("XDG_CONFIG_HOME");
    hadConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config));
    QDesktopServices::setUrlHandler(QStringLiteral("file"), &handler, "open");
    updater.setTempRootForTests(root);
    signer = std::make_unique<TestSigner>();
    setUpdateSigningPublicKeyForTests(signer->publicKeyBase64());
    server.start();
    updater.setApiUrl(QUrl(server.url(QStringLiteral("/release.json"))));
    updater.setCurrentVersionForTests(QStringLiteral("0.0.1"));
    updater.setTargetForTests(currentUpdateTarget().platform, currentUpdateTarget().arch);
    connect(&updater, &Updater::downloadFinished, this, [this] { ++downloads; });
#if !defined(Q_OS_MACOS)
    enableFakeInstaller();
#endif
    timer.setInterval(5);
    connect(&timer, &QTimer::timeout, this, [this] {
      QWidget *modal = QApplication::activeModalWidget();
      auto *dialog = qobject_cast<QDialog *>(modal);
      if (!dialog || !dialog->isVisible())
        return;
      if (dialog->objectName() == QLatin1String("updateInstallProgress")) {
        sawProgress = true;
        progressWasModal = dialog->isModal();
        return;
      }
      SeenDialog seen;
      seen.name = dialog->objectName();
      seen.title = dialog->windowTitle();
      for (QLabel *label : dialog->findChildren<QLabel *>())
        seen.text += label->text() + QLatin1Char('\n');
      if (auto *details = dialog->findChild<QPlainTextEdit *>(QStringLiteral("updateFallbackDetails"))) {
        seen.hasDetails = true;
        seen.details = details->toPlainText();
      }
      seenDialogs.append(seen);
      if (auto *install = dialog->findChild<QPushButton *>(QStringLiteral("install"))) {
        install->click();
      } else if (dialog->objectName() == QLatin1String("updateFallbackDialog")) {
        dialog->findChild<QPushButton *>(QStringLiteral("copyUpdateCommand"))->click();
        copiedCommand = QGuiApplication::clipboard()->text();
        dialog->findChild<QPushButton *>(QStringLiteral("copyUpdatePath"))->click();
        copiedPath = QGuiApplication::clipboard()->text();
        if (auto *toggle = dialog->findChild<QPushButton *>(QStringLiteral("updateFallbackShowDetails"))) {
          toggle->click();
          detailsShown = dialog->findChild<QPlainTextEdit *>(QStringLiteral("updateFallbackDetails"))->isVisible();
        }
        if (openFolder)
          dialog->findChild<QPushButton *>(QStringLiteral("openUpdateFolder"))->click();
        dialog->findChild<QPushButton *>(QStringLiteral("closeUpdateFallback"))->click();
      } else if (dialog->objectName() == QLatin1String("updateRestartDialog")) {
        dialog->findChild<QPushButton *>(restart ? QStringLiteral("restartNow") : QStringLiteral("restartLater"))->click();
      } else {
        dialog->accept();
      }
    });
    timer.start();
  }

  void enableFakeInstaller() {
    updater.setLinuxInstallerForTests(
        [this] {
          if (!fake.tamper.isEmpty()) {
            for (const QString &dir : QDir(root).entryList({QStringLiteral("zledger-update-*")},
                                                           QDir::Dirs | QDir::NoDotAndDotDot)) {
              for (const QString &file :
                   QDir(QDir(root).filePath(dir)).entryList({QStringLiteral("*.deb")}, QDir::Files)) {
                const QString path = QDir(QDir(root).filePath(dir)).filePath(file);
                if (fake.tamper == QLatin1String("symlink")) {
                  const QString other = QDir(outside).filePath(QStringLiteral("same-content.deb"));
                  writeTestFile(other, readTestFile(path));
                  QFile::remove(path);
                  QFile::link(other, path);
                } else {
                  writeTestFile(path, QByteArray("changed after verification"));
                }
              }
            }
          }
          return fake.available ? QStringLiteral("/usr/bin/pkexec") : QString();
        },
        [this](const linuxupdate::Command &command, Updater::InstallDone done) {
          fake.commands.append(command);
          const QString path = command.arguments.value(3);
          const QString dir = QFileInfo(path).absolutePath();
          fake.installedBytes = readTestFile(path);
          fake.dirMode = modeOf(dir);
          fake.fileMode = modeOf(path);
          fake.privateDuringRun = QFileInfo::exists(path);
          if (fake.hold) {
            fake.pending = std::move(done);
            return;
          }
          QTimer::singleShot(40, this, [this, done] { done(fake.result); });
        });
  }

  void useLinuxTarget() {
    linuxTarget = true;
    updater.setTargetForTests(UpdatePlatform::Linux, QStringLiteral("x86_64"));
    enableFakeInstaller();
  }

  ~UpdateSession() override {
    timer.stop();
    QDesktopServices::unsetUrlHandler(QStringLiteral("file"));
    if (hadConfig)
      qputenv("XDG_CONFIG_HOME", oldConfig);
    else
      qunsetenv("XDG_CONFIG_HOME");
  }

  // Starts a manual check and clicks Install. Returns the newly created,
  // kept directory on success, or an empty string.
  bool run(const QString &version, bool corrupt = false, QString *kept = nullptr) {
    const UpdateTarget target = linuxTarget ? UpdateTarget{UpdatePlatform::Linux, QStringLiteral("x86_64")}
                                            : currentUpdateTarget();
    const QString packageName = packageAssetName(version, target.platform, target.arch);
    const QByteArray bytes = "synthetic package " + version.toUtf8();
    QByteArray sums;
    for (const QString &name : expectedReleasePackages(version))
      sums += sha256Hex(name == packageName ? bytes : QByteArray("other")) + "  " + name.toUtf8() + "\n";
    server.files.clear();
    server.files.insert(QStringLiteral("/SHA256SUMS"), sums);
    server.files.insert(QStringLiteral("/SHA256SUMS.minisig"), signer->sign(sums));
    for (const QString &name : expectedReleasePackages(version))
      server.files.insert(QStringLiteral("/") + name,
                          name != packageName ? QByteArray("other") : corrupt ? QByteArray("corrupt package") : bytes);
    server.files.insert(QStringLiteral("/release.json"), releaseJson(version, server));

    const QStringList before = QDir(root).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
    QSignalSpy spy(&updater, &Updater::downloadFinished);
    updater.checkNow();
    if (spy.isEmpty() && !spy.wait(5000))
      return false;
    if (spy.isEmpty() || !spy.first().at(0).toBool())
      return false;
    if (kept) {
      kept->clear();
      const auto after = QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
      for (const QFileInfo &info : after) {
        if (!before.contains(info.fileName()) && QFileInfo::exists(info.filePath() + "/.zledger-keep"))
          *kept = info.filePath();
      }
    }
    return true;
  }

  QTemporaryDir sandbox;
  QString root;
  QString outside;
  QByteArray oldConfig;
  bool hadConfig = false;
  FileUrlHandler handler;
  LocalServer server;
  std::unique_ptr<TestSigner> signer;
  FakeInstaller fake;
  QList<SeenDialog> seenDialogs;
  bool sawProgress = false;
  bool progressWasModal = false;
  bool restart = false;
  bool openFolder = false;
  bool detailsShown = false;
  bool linuxTarget = false;
  int downloads = 0;
  QString copiedCommand;
  QString copiedPath;
  Updater updater{nullptr};
  QTimer timer;
};

} // namespace

class TstUpdate : public QObject {
  Q_OBJECT
private slots:
  void init() { setUpdateSigningPublicKeyForTests(QString()); }

  void semverCompare() {
    QVERIFY(SemVer::parse(QStringLiteral("v0.3.0")).valid);
    QCOMPARE(SemVer::compare(SemVer::parse(QStringLiteral("0.3.0")), SemVer::parse(QStringLiteral("0.2.0"))), 1);
    QCOMPARE(SemVer::compare(SemVer::parse(QStringLiteral("0.3.0-rc.1")), SemVer::parse(QStringLiteral("0.3.0"))), -1);
    QCOMPARE(SemVer::compare(SemVer::parse(QStringLiteral("1.0.0")), SemVer::parse(QStringLiteral("1.0.0+build"))), 0);
    QVERIFY(isNewerVersion(QStringLiteral("v0.3.0"), QStringLiteral("0.2.0")));
    QVERIFY(!isNewerVersion(QStringLiteral("0.2.0"), QStringLiteral("0.3.0")));
    QVERIFY(!isNewerVersion(QStringLiteral("0.3.0-rc.1"), QStringLiteral("0.3.0")));
    QVERIFY(isNewerVersion(QStringLiteral("0.3.0"), QStringLiteral("0.3.0-rc.1")));
  }

  void assetSelectionPerPlatform() {
    const QString version = QStringLiteral("0.3.0");
    QCOMPARE(packageAssetName(version, UpdatePlatform::Linux, QStringLiteral("x86_64")),
             QStringLiteral("zledger_0.3.0_amd64.deb"));
    QCOMPARE(packageAssetName(version, UpdatePlatform::Linux, QStringLiteral("amd64")),
             QStringLiteral("zledger_0.3.0_amd64.deb"));
    QCOMPARE(packageAssetName(version, UpdatePlatform::MacOS, QStringLiteral("arm64")),
             QStringLiteral("zledger-0.3.0-Darwin.dmg"));
    QCOMPARE(packageAssetName(version, UpdatePlatform::MacOS, QStringLiteral("aarch64")),
             QStringLiteral("zledger-0.3.0-Darwin.dmg"));
    QVERIFY(packageAssetName(version, UpdatePlatform::MacOS, QStringLiteral("x86_64")).isEmpty());
    QVERIFY(packageAssetName(version, UpdatePlatform::Linux, QStringLiteral("arm64")).isEmpty());

    LocalServer server;
    QVERIFY(server.start());
    QString error;
    const auto release = ReleaseInfo::fromJson(releaseJson(version, server), &error);
    QVERIFY2(release.has_value(), qPrintable(error));
    const auto linux = selectPackageAsset(*release, UpdatePlatform::Linux, QStringLiteral("x86_64"));
    const auto arm = selectPackageAsset(*release, UpdatePlatform::MacOS, QStringLiteral("arm64"));
    const auto intel = selectPackageAsset(*release, UpdatePlatform::MacOS, QStringLiteral("x86_64"));
    QVERIFY(linux && arm);
    QVERIFY(!intel);
    QCOMPARE(linux->name, packageAssetName(version, UpdatePlatform::Linux, QStringLiteral("x86_64")));
    QCOMPARE(arm->name, packageAssetName(version, UpdatePlatform::MacOS, QStringLiteral("arm64")));
    QVERIFY(linux->name != arm->name);
    QCOMPARE(expectedReleasePackages(version),
             QStringList({QStringLiteral("zledger_0.3.0_amd64.deb"), QStringLiteral("zledger-0.3.0-Darwin.dmg")}));
  }

  void releaseWorkflowMatchesSelection() {
    const QString version = QString::fromLatin1(kVersionString);
    QFile workflow(QStringLiteral(ZLEDGER_SOURCE_DIR "/.github/workflows/release.yml"));
    QVERIFY2(workflow.open(QIODevice::ReadOnly), qPrintable(workflow.errorString()));
    const QString text = QString::fromUtf8(workflow.readAll());

    QHash<QString, QString> jobs;
    QString current;
    bool inJobs = false;
    const QRegularExpression jobStart(QStringLiteral("^  ([A-Za-z0-9_-]+):\\s*$"));
    for (const QString &line : text.split(QLatin1Char('\n'))) {
      if (line == QLatin1String("jobs:")) {
        inJobs = true;
        continue;
      }
      if (!inJobs)
        continue;
      const auto m = jobStart.match(line);
      if (m.hasMatch())
        current = m.captured(1);
      if (!current.isEmpty())
        jobs[current] += line + QLatin1Char('\n');
    }
    for (const char *job : {"linux", "macos", "asset-gate", "publish"})
      QVERIFY2(jobs.contains(QString::fromLatin1(job)), job);

    struct Target {
      QString job;
      QString runner;
      UpdatePlatform platform;
      QString arch;
    };
    const QList<Target> targets = {
        {QStringLiteral("linux"), QStringLiteral("ubuntu-24.04"), UpdatePlatform::Linux, QStringLiteral("amd64")},
        {QStringLiteral("macos"), QStringLiteral("macos-15"), UpdatePlatform::MacOS, QStringLiteral("arm64")}};

    // Build a mock release from the packages each build job uploads.
    ReleaseInfo release;
    release.tag = QStringLiteral("v") + version;
    release.version = SemVer::parse(version);
    QHash<QString, QString> uploaded;
    for (const Target &t : targets) {
      const QString job = jobs.value(t.job);
      QVERIFY2(job.contains(QStringLiteral("    runs-on: ") + t.runner + QLatin1Char('\n')), qPrintable(t.job));
      QVERIFY(job.contains(QStringLiteral("name: zledger-release-") + t.job + QLatin1Char('\n')));
      const QRegularExpression packagePath(QStringLiteral("^\\s+build/(zledger\\S+\\.(?:deb|dmg))\\s*$"),
                                           QRegularExpression::MultilineOption);
      auto matches = packagePath.globalMatch(job);
      QStringList names;
      while (matches.hasNext()) {
        QString name = matches.next().captured(1);
        const qsizetype star = name.indexOf(QLatin1Char('*'));
        QVERIFY2(star >= 0, qPrintable(name));
        name.replace(star, 1, version);
        if (name == QStringLiteral("zledger-server_") + version + QStringLiteral("_amd64.deb"))
          continue; // separate server package; desktop updates never select it
        names << name;
      }
      QCOMPARE(names.size(), 1);
      uploaded.insert(t.job, names.first());
      ReleaseAsset a;
      a.name = names.first();
      a.url = QStringLiteral("https://example.com/") + a.name;
      release.assets << a;
    }

    const QString gate = jobs.value(QStringLiteral("asset-gate"));
    QVERIFY(gate.contains(QStringLiteral("scripts/release-asset-gate.sh dist \"$version\"")));
    QFile gateScript(QStringLiteral(ZLEDGER_SOURCE_DIR "/scripts/release-asset-gate.sh"));
    QVERIFY(gateScript.open(QIODevice::ReadOnly));
    const QString gateText = QString::fromUtf8(gateScript.readAll());
    QVERIFY(gateText.contains(QStringLiteral("check-macos-dmg.sh")));
    QStringList gateFiles;
    const QRegularExpression gateFile(QStringLiteral("^(?:linux|mac)=\"zledger-release-([a-z0-9-]+)/([^\"]+)\"$"),
                                      QRegularExpression::MultilineOption);
    auto gateMatches = gateFile.globalMatch(gateText);
    while (gateMatches.hasNext()) {
      const auto m = gateMatches.next();
      QString name = m.captured(2);
      name.replace(QStringLiteral("${version}"), version);
      QCOMPARE(name, uploaded.value(m.captured(1)));
      gateFiles << name;
    }

    const QString publish = jobs.value(QStringLiteral("publish"));
    const qsizetype publishStart = publish.indexOf(QStringLiteral("gh release create \"$GITHUB_REF_NAME\""));
    QVERIFY(publishStart >= 0);
    QStringList published;
    const QRegularExpression outFile(QStringLiteral("out/([^\\s\"\\\\]+)"));
    auto publishMatches = outFile.globalMatch(publish.mid(publishStart));
    while (publishMatches.hasNext()) {
      QString name = publishMatches.next().captured(1);
      name.replace(QStringLiteral("${version}"), version);
      published << name;
    }

    QStringList selectedNames;
    for (const Target &t : targets) {
      const auto selected = selectPackageAsset(release, t.platform, t.arch);
      QVERIFY2(selected.has_value(), qPrintable(t.job));
      QCOMPARE(selected->name, uploaded.value(t.job));
      selectedNames << selected->name;
      const QString copied = QStringLiteral("dist/zledger-release-%1/%2").arg(t.job, selected->name);
      QString expanded = publish;
      expanded.replace(QStringLiteral("${version}"), version);
      QVERIFY2(expanded.contains(copied), qPrintable(copied));
    }
    QCOMPARE(selectedNames, expectedReleasePackages(version));

    QStringList expectedPublished = selectedNames;
    expectedPublished << QStringLiteral("zledger-server_") + version + QStringLiteral("_amd64.deb");
    expectedPublished << QStringLiteral("SHA256SUMS") << QStringLiteral("SHA256SUMS.minisig");
    gateFiles.sort();
    selectedNames.sort();
    published.sort();
    expectedPublished.sort();
    QCOMPARE(gateFiles, selectedNames);
    QCOMPARE(published, expectedPublished);

    QVERIFY(gate.contains(QStringLiteral("needs: [linux, macos]")));
    const QRegularExpression publishNeeds(QStringLiteral("^    needs:.*\\basset-gate\\b.*$"),
                                          QRegularExpression::MultilineOption);
    QVERIFY(publishNeeds.match(publish).hasMatch());
  }

  void missingAssetMessage() {
    QCOMPARE(missingBuildMessage(QStringLiteral("0.3.0"), UpdatePlatform::MacOS, QStringLiteral("x86_64")),
             QStringLiteral("zledger v0.3.0 has no build for macOS x86_64."));
    QCOMPARE(missingBuildMessage(QStringLiteral("v0.4.1"), UpdatePlatform::Linux, QStringLiteral("amd64")),
             QStringLiteral("zledger v0.4.1 has no build for Linux amd64."));

    LocalServer server;
    QVERIFY(server.start());
    const QString version = QStringLiteral("0.3.0");
    auto release = ReleaseInfo::fromJson(releaseJson(version, server));
    QVERIFY(release);
    QVERIFY(!selectPackageAsset(*release, UpdatePlatform::MacOS, QStringLiteral("x86_64")));
    // Even a leftover Intel DMG from an older release is not offered.
    ReleaseAsset legacy;
    legacy.name = QStringLiteral("zledger-0.3.0-Darwin-x86_64.dmg");
    legacy.url = QStringLiteral("https://example.com/zledger-0.3.0-Darwin-x86_64.dmg");
    release->assets.append(legacy);
    QVERIFY(!selectPackageAsset(*release, UpdatePlatform::MacOS, QStringLiteral("x86_64")));

    QTemporaryDir dir;
    UpdateDownloader downloader;
    downloader.setTarget(UpdatePlatform::MacOS, QStringLiteral("x86_64"));
    TestSigner signer;
    setUpdateSigningPublicKeyForTests(signer.publicKeyBase64());
    QSignalSpy spy(&downloader, &UpdateDownloader::finished);
    downloader.start(*release, dir.path());
    QVERIFY(spy.wait(3000));
    QCOMPARE(spy.first().at(0).toBool(), false);
    QCOMPARE(spy.first().at(2).toString(), QStringLiteral("zledger v0.3.0 has no build for macOS x86_64."));
  }

  void embeddedPublicKeyMatchesRepository() {
    // The test override does not affect the compiled-in key.
    const QString embedded = QString::fromLatin1(kUpdateSigningPublicKey);
    QFile file(QStringLiteral(ZLEDGER_SOURCE_DIR "/packaging/minisign.pub"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = file.readAll().split('\n');
    QVERIFY(lines.size() >= 2);
    QCOMPARE(embedded, QString::fromLatin1(lines.at(1).trimmed()));
    QCOMPARE(embedded, QStringLiteral("RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB"));
    const auto parsed = MinisignPublicKey::parse(embedded);
    QVERIFY(parsed.has_value());

    TestSigner signer;
    setUpdateSigningPublicKeyForTests(signer.publicKeyBase64());
    QCOMPARE(updateSigningPublicKey(), signer.publicKeyBase64());
    QVERIFY(updateSigningPublicKey() != embedded);
  }

  void noPublicKeyConfigured() {
    setUpdateSigningPublicKeyForTests(QString());
    QVERIFY(updateSigningPublicKey().isEmpty());
    LocalServer server;
    QVERIFY(server.start());
    const auto release = ReleaseInfo::fromJson(releaseJson(QStringLiteral("0.3.0"), server));
    QVERIFY(release);
    QTemporaryDir dir;
    UpdateDownloader downloader;
    QSignalSpy spy(&downloader, &UpdateDownloader::finished);
    downloader.start(*release, dir.path());
    QVERIFY(spy.wait(3000));
    QCOMPARE(spy.first().at(0).toBool(), false);
    QVERIFY(spy.first().at(2).toString().contains(QStringLiteral("no update-signing key")));
  }

  void downloadVerification() {
    TestSigner signer;
    setUpdateSigningPublicKeyForTests(signer.publicKeyBase64());
    LocalServer server;
    QVERIFY(server.start());
    const QString version = QStringLiteral("0.3.0");
    const UpdateTarget target = currentUpdateTarget();
    const QString packageName = packageAssetName(version, target.platform, target.arch);
    QVERIFY(!packageName.isEmpty());
    const QByteArray packageBytes = "synthetic package bytes";
    QByteArray sums;
    for (const QString &name : expectedReleasePackages(version))
      sums += sha256Hex(name == packageName ? packageBytes : QByteArray("other")) + "  " + name.toUtf8() + "\n";
    const QByteArray signature = signer.sign(sums);

    auto serve = [&](const QByteArray &sumsBody, const QByteArray &sigBody, const QByteArray &pkgBody) {
      server.files.clear();
      server.files.insert(QStringLiteral("/SHA256SUMS"), sumsBody);
      server.files.insert(QStringLiteral("/SHA256SUMS.minisig"), sigBody);
      for (const QString &name : expectedReleasePackages(version))
        server.files.insert(QStringLiteral("/") + name, name == packageName ? pkgBody : QByteArray("other"));
      server.files.insert(QStringLiteral("/release.json"), releaseJson(version, server));
    };

    auto download = [&](QString *error) {
      const auto release = ReleaseInfo::fromJson(server.files.value(QStringLiteral("/release.json")));
      QTemporaryDir dir;
      UpdateDownloader downloader;
      downloader.setTarget(target.platform, target.arch);
      QSignalSpy spy(&downloader, &UpdateDownloader::finished);
      downloader.start(*release, dir.path());
      if (!spy.wait(5000)) {
        *error = QStringLiteral("download timed out");
        return false;
      }
      *error = spy.first().at(2).toString();
      if (!spy.first().at(0).toBool())
        return false;
      QFile f(spy.first().at(1).toString());
      return f.open(QIODevice::ReadOnly) && f.readAll() == packageBytes;
    };

    serve(sums, signature, packageBytes);
    QString error;
    QVERIFY2(download(&error), qPrintable(error));

    serve(sums, signature, "tampered package");
    QVERIFY(!download(&error));
    QVERIFY2(error.contains(QStringLiteral("SHA256")), qPrintable(error));

    QByteArray badSig = signature;
    badSig.replace("trusted comment:", "trusted comment: altered");
    serve(sums, badSig, packageBytes);
    QVERIFY(!download(&error));
    QVERIFY2(error.contains(QStringLiteral("signature")), qPrintable(error));
  }

  void startupCheckDefaultMatchesZwriter() {
    QVERIFY(UpdatePolicy::kDefaultCheckAtStartup);
  }

  void setTargetForTestsOverridesEffectiveTarget() {
    Updater updater(nullptr);
    updater.setTargetForTests(UpdatePlatform::MacOS, QStringLiteral("x86_64"));
    const UpdateTarget t = updater.effectiveTarget();
    QCOMPARE(t.platform, UpdatePlatform::MacOS);
    QCOMPARE(t.arch, QStringLiteral("x86_64"));
  }


  void cleanupAtStartupAndBeforeDownload_data() {
    QTest::addColumn<QString>("trigger");
    QTest::newRow("startup") << QStringLiteral("startup");
    QTest::newRow("before download") << QStringLiteral("download");
    QTest::newRow("direct") << QStringLiteral("direct");
  }

  void cleanupAtStartupAndBeforeDownload() {
    QFETCH(QString, trigger);
    UpdateSession s;
    QString kept;
    QVERIFY(s.run(QStringLiteral("1.0.0"), false, &kept));
    QVERIFY(!kept.isEmpty());
    const UpdateTarget target = currentUpdateTarget();
    const QString packageName = packageAssetName(QStringLiteral("1.0.0"), target.platform, target.arch);
    const QString package = QDir(kept).filePath(packageName);
#if defined(Q_OS_MACOS)
    QCOMPARE(s.handler.opened.size(), 1);
    QCOMPARE(s.handler.opened.first().toLocalFile(), package);
#else
    QVERIFY(s.handler.opened.isEmpty());
    QCOMPARE(s.fake.commands.size(), 1);
#endif
    const QJsonObject marker = QJsonDocument::fromJson(readTestFile(QDir(kept).filePath(".zledger-keep"))).object();
    QCOMPARE(marker.value("version").toString(), QStringLiteral("1.0.0"));
    QCOMPARE(marker.value("file").toString(), packageName);

    const QString stale = QDir(s.root).filePath("zledger-update-stale");
    const QString fresh = QDir(s.root).filePath("zledger-update-fresh");
    const QString other = QDir(s.root).filePath("other-temp-dir");
    const QString link = QDir(s.root).filePath("zledger-update-link");
    const QString insideTarget = QDir(s.root).filePath("inside-target");
    const QString insideLink = QDir(s.root).filePath("zledger-update-inside");
    const QString brokenLink = QDir(s.root).filePath("zledger-update-broken");
    for (const QString &dir : {stale, fresh, other, insideTarget})
      QVERIFY(QDir().mkpath(dir));

    writeTestFile(QDir(s.outside).filePath("precious.txt"), "keep outside");
    writeTestFile(QDir(insideTarget).filePath("precious.txt"), "keep inside");
    writeTestFile(QDir(stale).filePath("partial"), "partial");
    QVERIFY(QFile::link(s.outside, link));
    QVERIFY(QFile::link(insideTarget, insideLink));
    QVERIFY(QFile::link(QDir(s.outside).filePath("missing"), brokenLink));
    QVERIFY(QDir().mkpath(QDir(stale).filePath("nested")));
    QVERIFY(QFile::link(s.outside, QDir(stale).filePath("nested/outside-link")));

    for (const QString &dir : {kept, stale, other, link, insideLink, brokenLink, insideTarget})
      ageDirectory(dir);
    QVERIFY(QFileInfo(kept).lastModified().secsTo(QDateTime::currentDateTime()) >= 47 * 60 * 60);

    if (trigger == "startup") {
      // Cleanup runs even when automatic update checks are disabled.
      Updater::setCheckAtStartupEnabled(false);
      s.updater.scheduleStartupCheck(0);
      QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(stale), 3000);
    } else if (trigger == "download") {
      // The next download fails verification, which must leave the earlier
      // verified package untouched.
      QVERIFY(!s.run(QStringLiteral("1.0.1"), true));
    } else {
      Updater::cleanupStaleTempDirs(QDateTime::currentDateTimeUtc(), s.root);
    }

    QVERIFY(QFileInfo(kept).isDir());
    QCOMPARE(readTestFile(package), QByteArray("synthetic package 1.0.0"));
    QVERIFY(QFileInfo::exists(QDir(kept).filePath(".zledger-keep")));
    QVERIFY(!QFileInfo::exists(stale));
    QVERIFY(QFileInfo(fresh).isDir());
    QVERIFY(QFileInfo(other).isDir());
    QVERIFY(symlinkExists(link));
    QVERIFY(symlinkExists(insideLink));
    QVERIFY(symlinkExists(brokenLink));
    QCOMPARE(readTestFile(QDir(s.outside).filePath("precious.txt")), QByteArray("keep outside"));
    QCOMPARE(readTestFile(QDir(insideTarget).filePath("precious.txt")), QByteArray("keep inside"));
  }

  void newerVerifiedPackageReplacesOlderKeptPackages() {
    QString first;
    QString second;
    QString third;
    UpdateSession s;
    QVERIFY(s.run(QStringLiteral("1.1.0"), false, &first));
    QVERIFY(!first.isEmpty());

    // A symlink with a marker-like target must never be pruned as a package.
    const QString link = QDir(s.root).filePath("zledger-update-link");
    writeTestFile(QDir(s.outside).filePath(".zledger-keep"), readTestFile(QDir(first).filePath(".zledger-keep")));
    writeTestFile(QDir(s.outside).filePath("precious.txt"), "keep outside");
    QVERIFY(QFile::link(s.outside, link));

    const QString fresh = QDir(s.root).filePath("zledger-update-fresh");
    QVERIFY(QDir().mkpath(fresh));

    // Failed verification does not replace the kept package.
    QVERIFY(!s.run(QStringLiteral("1.2.0"), true));
    QVERIFY(QFileInfo(first).isDir());

    QVERIFY(s.run(QStringLiteral("1.2.0"), false, &second));
    QVERIFY(!second.isEmpty());
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(QFileInfo(second).isDir());

    // Re-downloading the same version keeps only the latest download.
    QVERIFY(s.run(QStringLiteral("1.2.0"), false, &third));
    QVERIFY(!third.isEmpty());
    QVERIFY(!QFileInfo::exists(second));
    QVERIFY(QFileInfo(third).isDir());

    // Downloading an older version must not delete a newer verified package.
    QString older;
    QVERIFY(s.run(QStringLiteral("1.0.0"), false, &older));
    QVERIFY(!older.isEmpty());
    QVERIFY(QFileInfo(third).isDir());

    QVERIFY(QFileInfo(fresh).isDir());
    QVERIFY(symlinkExists(link));
    QCOMPARE(readTestFile(QDir(s.outside).filePath("precious.txt")), QByteArray("keep outside"));
#if defined(Q_OS_MACOS)
    QCOMPARE(s.handler.opened.size(), 4);
#else
    QVERIFY(s.handler.opened.isEmpty());
    QCOMPARE(s.fake.commands.size(), 4);
#endif
  }

  void keptPackagesSurviveUpdaterDestruction() {
    UpdateSession s;
    QString kept;
    QVERIFY(s.run(QStringLiteral("1.0.0"), false, &kept));
    QVERIFY(!kept.isEmpty());
    {
      // A separate updater has no retained download of its own.
      Updater next(nullptr);
      next.setTempRootForTests(s.root);
      ageDirectory(kept);
      Updater::setCheckAtStartupEnabled(false);
      next.scheduleStartupCheck(0);
      const QString stale = QDir(s.root).filePath("zledger-update-stale");
      QVERIFY(QDir().mkpath(stale));
      ageDirectory(stale);
      QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(stale), 3000);
      QVERIFY(QFileInfo(kept).isDir());
    }
    QVERIFY(QFileInfo(kept).isDir());
  }

  void manualCheckOffersSkippedVersion() {
    UpdateSession s;
    UpdateState state = UpdateState::load();
    state.skippedVersion = QStringLiteral("v1.0.0");
    state.save();
    QVERIFY(s.run(QStringLiteral("1.0.0")));
  }

  void linuxInstallerPureHelpers() {
    const QString path = QStringLiteral("/tmp/private folder/zledger_1.2.3_amd64.deb");
    const linuxupdate::Command c = linuxupdate::installCommand(QStringLiteral("/usr/bin/pkexec"), path);
    QCOMPARE(c.program, QStringLiteral("/usr/bin/pkexec"));
    QCOMPARE(c.arguments, (QStringList{QStringLiteral("/usr/bin/apt-get"), QStringLiteral("install"),
                                       QStringLiteral("-y"), path}));
    const auto relative = linuxupdate::installCommand(QStringLiteral("/usr/bin/pkexec"), QStringLiteral("a.deb"));
    QVERIFY(QDir::isAbsolutePath(relative.arguments.last()));

    const QString selected = packageAssetName(QStringLiteral("1.2.3"), UpdatePlatform::Linux, QStringLiteral("x86_64"));
    QCOMPARE(selected, packageAssetName(QStringLiteral("1.2.3"), UpdatePlatform::Linux, QStringLiteral("amd64")));
    QCOMPARE(linuxupdate::manualCommand(QStringLiteral("/tmp/") + selected),
             QStringLiteral("sudo apt install ./zledger_1.2.3_amd64.deb"));
    QCOMPARE(linuxupdate::manualCommand(QStringLiteral("/tmp/zledger_1.2.3_arm64.deb")),
             QStringLiteral("sudo apt install ./zledger_1.2.3_arm64.deb"));
    QCOMPARE(linuxupdate::manualCommand(QStringLiteral("/tmp/a b.deb")),
             QStringLiteral("sudo apt install './a b.deb'"));

    using linuxupdate::Status;
    QCOMPARE(linuxupdate::mapResult({0, false, false, {}}), Status::Installed);
    QCOMPARE(linuxupdate::mapResult({126, false, false, {}}), Status::Canceled);
    QCOMPARE(linuxupdate::mapResult({127, false, false, {}}), Status::NotAuthorized);
    QCOMPARE(linuxupdate::mapResult({100, false, false, {}}), Status::Failed);
    QCOMPARE(linuxupdate::mapResult({1, false, false, {}}), Status::Failed);
    QCOMPARE(linuxupdate::mapResult({0, true, false, {}}), Status::Failed);
    QCOMPARE(linuxupdate::mapResult({-1, false, true, {}}), Status::Failed);

    const linuxupdate::Result failure{100, false, false, QStringLiteral("E: synthetic failure\n")};
    const auto f = linuxupdate::fallback(Status::Failed, path, failure);
    QCOMPARE(f.command, QStringLiteral("sudo apt install ./zledger_1.2.3_amd64.deb"));
    QCOMPARE(f.path, path);
    QCOMPARE(f.folder, QStringLiteral("/tmp/private folder"));
    QVERIFY(f.text.contains(f.command));
    QVERIFY(f.text.contains(path));
    QVERIFY(f.details.contains(QStringLiteral("100")));
    QVERIFY(f.details.contains(QStringLiteral("E: synthetic failure")));
    QVERIFY(linuxupdate::fallback(Status::Canceled, path).text.contains(QStringLiteral("canceled")));
    QVERIFY(linuxupdate::fallback(Status::NotAuthorized, path).text.contains(QStringLiteral("Authorization")));
    QVERIFY(linuxupdate::fallback(Status::PkexecMissing, path).text.contains(QStringLiteral("pkexec")));
    QVERIFY(linuxupdate::fallback(Status::Canceled, path).details.isEmpty());
    QCOMPARE(linuxupdate::installedBinary(), QStringLiteral("/usr/bin/zledger"));
  }

  void linuxInstallFlow_data() {
    QTest::addColumn<QString>("scenario");
    for (const char *name : {"success", "success-restart", "cancel", "unauthorized", "missing", "apt-failure",
                             "crash", "start-failure"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }

  void linuxInstallFlow() {
    QFETCH(QString, scenario);
    UpdateSession s;
    s.useLinuxTarget();
    s.openFolder = true;
    s.restart = scenario == QLatin1String("success-restart");
    if (scenario == QLatin1String("cancel"))
      s.fake.result.exitCode = 126;
    else if (scenario == QLatin1String("unauthorized"))
      s.fake.result.exitCode = 127;
    else if (scenario == QLatin1String("missing"))
      s.fake.available = false;
    else if (scenario == QLatin1String("apt-failure"))
      s.fake.result = {100, false, false, QStringLiteral("E: Sub-process dpkg returned an error")};
    else if (scenario == QLatin1String("crash"))
      s.fake.result = {-1, true, false, QStringLiteral("synthetic crash")};
    else if (scenario == QLatin1String("start-failure"))
      s.fake.result = {-1, false, true, QStringLiteral("synthetic start failure")};
    QSignalSpy restartSpy(&s.updater, &Updater::restartRequested);

    QString kept;
    QVERIFY(s.run(QStringLiteral("1.0.0"), false, &kept));
    QVERIFY(!kept.isEmpty());
    const QString name = QStringLiteral("zledger_1.0.0_amd64.deb");
    const QString package = QDir(kept).filePath(name);
    QCOMPARE(readTestFile(package), QByteArray("synthetic package 1.0.0"));
    QVERIFY(QFileInfo::exists(QDir(kept).filePath(QStringLiteral(".zledger-keep"))));

    if (scenario == QLatin1String("missing")) {
      QVERIFY(s.fake.commands.isEmpty());
      QVERIFY(!s.sawProgress);
    } else {
      QCOMPARE(s.fake.commands.size(), 1);
      const auto command = s.fake.commands.first();
      QCOMPARE(command.program, QStringLiteral("/usr/bin/pkexec"));
      QCOMPARE(command.arguments.size(), 4);
      QCOMPARE(command.arguments.mid(0, 3),
               (QStringList{QStringLiteral("/usr/bin/apt-get"), QStringLiteral("install"), QStringLiteral("-y")}));
      const QString copy = command.arguments.last();
      QVERIFY(QDir::isAbsolutePath(copy));
      QVERIFY(copy != package);
      QCOMPARE(QFileInfo(copy).fileName(), name);
      QCOMPARE(s.fake.installedBytes, QByteArray("synthetic package 1.0.0"));
      QCOMPARE(s.fake.dirMode, 0700);
      QCOMPARE(s.fake.fileMode, 0600);
      QVERIFY(!QFileInfo::exists(QFileInfo(copy).absolutePath()));
      QVERIFY(s.sawProgress);
      QVERIFY(s.progressWasModal);
    }

    QVERIFY(s.seenDialogs.size() >= 2);
    const SeenDialog last = s.seenDialogs.last();
    if (scenario.startsWith(QLatin1String("success"))) {
      QCOMPARE(last.name, QStringLiteral("updateRestartDialog"));
      QCOMPARE(restartSpy.size(), s.restart ? 1 : 0);
      QVERIFY(s.handler.opened.isEmpty());
    } else {
      QCOMPARE(last.name, QStringLiteral("updateFallbackDialog"));
      QCOMPARE(restartSpy.size(), 0);
      const QString command = QStringLiteral("sudo apt install ./zledger_1.0.0_amd64.deb");
      QVERIFY(last.text.contains(command));
      QVERIFY(last.text.contains(package));
      QCOMPARE(s.copiedCommand, command);
      QCOMPARE(s.copiedPath, package);
      QCOMPARE(s.handler.opened.size(), 1);
      QCOMPARE(s.handler.opened.first().toLocalFile(), kept);
      const bool expectDetails = scenario != QLatin1String("cancel") && scenario != QLatin1String("unauthorized") &&
                                 scenario != QLatin1String("missing");
      QCOMPARE(last.hasDetails, expectDetails);
      if (expectDetails) {
        QVERIFY(s.detailsShown);
        QVERIFY(last.details.contains(s.fake.result.output));
      }
    }
    for (const QUrl &url : s.handler.opened)
      QVERIFY(QFileInfo(url.toLocalFile()).isDir());
  }

  void linuxInstallIsAsynchronousAndBlocksSecondCheck() {
    UpdateSession s;
    s.useLinuxTarget();
    s.fake.hold = true;
    // run() would wait for completion, so release the held installer from a timer.
    bool checked = false;
    bool completedEarly = false;
    QTimer release;
    connect(&release, &QTimer::timeout, &s, [&] {
      if (!s.fake.pending)
        return;
      release.stop();
      checked = true;
      completedEarly = s.downloads != 0;
      QSignalSpy checks(&s.updater, &Updater::checkFinished);
      s.updater.checkNow();
      auto done = s.fake.pending;
      s.fake.pending = nullptr;
      done(s.fake.result);
    });
    release.start(5);
    QVERIFY(s.run(QStringLiteral("1.0.0")));
    QVERIFY(checked);
    QVERIFY(!completedEarly);
  }

  void linuxInstallRejectsChangedPackage_data() {
    QTest::addColumn<QString>("tamper");
    QTest::newRow("changed") << QStringLiteral("change");
    QTest::newRow("symlink") << QStringLiteral("symlink");
  }

  void linuxInstallRejectsChangedPackage() {
    QFETCH(QString, tamper);
    UpdateSession s;
    s.useLinuxTarget();
    s.fake.tamper = tamper;
    QVERIFY(!s.run(QStringLiteral("1.0.0")));
    QVERIFY(s.fake.commands.isEmpty());
    QVERIFY(s.handler.opened.isEmpty());
    QVERIFY(!s.seenDialogs.isEmpty());
    QCOMPARE(s.seenDialogs.last().name, QStringLiteral("updateInstallError"));
    for (const QString &entry : QDir(s.root).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
      QVERIFY(!entry.startsWith(QStringLiteral("zledger-update-install-")));
  }

  void linuxInstallUsesProductionProcessRunner() {
    // A harmless synthetic executable stands in for pkexec and records its
    // arguments. The real package manager is never started.
    UpdateSession s;
    const QString script = s.sandbox.filePath(QStringLiteral("fake-pkexec"));
    const QString args = s.sandbox.filePath(QStringLiteral("args.txt"));
    QByteArray body = "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\" >> '" + QFile::encodeName(args) +
                      "'; done\necho synthetic-out\necho synthetic-error >&2\nexit 100\n";
    writeTestFile(script, body);
    QCOMPARE(::chmod(QFile::encodeName(script).constData(), 0700), 0);
    s.linuxTarget = true;
    s.updater.setTargetForTests(UpdatePlatform::Linux, QStringLiteral("amd64"));
    s.updater.setLinuxInstallerForTests([script] { return script; }, nullptr);

    // On macOS an injected runner is needed to select the Linux flow; the
    // production runner is Linux-specific.
#if defined(Q_OS_MACOS)
    QSKIP("The production Linux process runner is selected on Linux.");
#else
    QVERIFY(s.run(QStringLiteral("1.0.0")));
    const QStringList recorded = QString::fromLocal8Bit(readTestFile(args)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(recorded.size(), 4);
    QCOMPARE(recorded.mid(0, 3),
             (QStringList{QStringLiteral("/usr/bin/apt-get"), QStringLiteral("install"), QStringLiteral("-y")}));
    QVERIFY(QDir::isAbsolutePath(recorded.last()));
    QVERIFY(!s.seenDialogs.isEmpty());
    const SeenDialog last = s.seenDialogs.last();
    QCOMPARE(last.name, QStringLiteral("updateFallbackDialog"));
    QVERIFY(last.details.contains(QStringLiteral("synthetic-out")));
    QVERIFY(last.details.contains(QStringLiteral("synthetic-error")));
    QVERIFY(s.handler.opened.isEmpty());
#endif
  }

  void macUpdaterInstallsOrOpensDiskImage_data() {
    QTest::addColumn<QString>("scenario");
    for (const char *name : {"success", "restart", "translocated", "mount-error", "wrong-app", "bad-signature"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }

  void macUpdaterInstallsOrOpensDiskImage() {
    QFETCH(QString, scenario);
    const auto reset = qScopeGuard([] { Updater::resetMacUpdateForTests(); });
    UpdateSession s;
    const QString base = QFileInfo(s.sandbox.path()).canonicalFilePath();
    const QString installed = base + (scenario == "translocated" ? "/AppTranslocation/id/d/zledger.app"
                                                                 : "/Applications/zledger.app");
    const auto makeApp = [](const QString &app, const QString &version, const QString &id) {
      QDir().mkpath(app + "/Contents/MacOS");
      const QJsonObject o{{"CFBundleIdentifier", id},
                          {"CFBundleShortVersionString", version},
                          {"CFBundleExecutable", "zledger"}};
      writeTestFile(app + "/Contents/Info.plist", QJsonDocument(o).toJson());
      writeTestFile(app + "/Contents/MacOS/zledger", "#!/bin/sh\nexit 0\n");
      ::chmod(QFile::encodeName(app + "/Contents/MacOS/zledger").constData(), 0755);
    };
    const QString id = QLatin1String(macupdate::kBundleId);
    makeApp(installed, "0.0.1", id);

    s.restart = scenario == "restart";
    QSignalSpy restarts(&s.updater, &Updater::restartRequested);
    s.updater.setMacInstallerForTests(installed, [scenario, id, makeApp](const macupdate::Command &c) {
      macupdate::Output o;
      o.ok = true;
      if (c.program == "/usr/bin/hdiutil" && c.arguments.value(0) == "attach") {
        if (scenario == "mount-error") {
          o.ok = false;
          o.error = "synthetic mount failure";
          return o;
        }
        const QString mnt = c.arguments.value(c.arguments.indexOf("-mountpoint") + 1);
        makeApp(mnt + "/zledger.app", "1.0.0", scenario == "wrong-app" ? QStringLiteral("com.example.other") : id);
      } else if (c.program == "/usr/bin/plutil") {
        o.out = readTestFile(c.arguments.last());
      } else if (c.program == "/usr/bin/ditto") {
        makeApp(c.arguments.value(1), "1.0.0", id);
      }
      return o;
    });

    QString kept;
    const bool ok = s.run(QStringLiteral("1.0.0"), scenario == "bad-signature", &kept);
    if (scenario == "bad-signature") {
      QVERIFY(!ok);
      QVERIFY(s.handler.opened.isEmpty());
      QVERIFY(Updater::macUpdatedBundle().isEmpty());
      return;
    }
    QVERIFY(ok);
    QVERIFY(!kept.isEmpty());
    QVERIFY(!s.seenDialogs.isEmpty());
    if (scenario == "success" || scenario == "restart") {
      QVERIFY(s.handler.opened.isEmpty());
      QCOMPARE(s.seenDialogs.last().name, QStringLiteral("updateRestartDialog"));
      QVERIFY(readTestFile(installed + "/Contents/Info.plist").contains("1.0.0"));
      QCOMPARE(Updater::macUpdatedBundle(), installed);
      if (scenario == "restart")
        QTRY_COMPARE(restarts.size(), 1);
      else
        QCOMPARE(restarts.size(), 0);
      QVERIFY(macupdate::recover(installed, "1.0.0").removed);
    } else {
      const UpdateTarget target = currentUpdateTarget();
      QCOMPARE(s.handler.opened.size(), 1);
      QCOMPARE(s.handler.opened.first().toLocalFile(),
               QDir(kept).filePath(packageAssetName("1.0.0", target.platform, target.arch)));
      QCOMPARE(s.seenDialogs.last().name, QStringLiteral("updateMacFallback"));
      QVERIFY(s.updater.lastMessage().contains("drag zledger.app to Applications") ||
              s.updater.lastMessage().contains("Drag zledger.app"));
      QVERIFY(readTestFile(installed + "/Contents/Info.plist").contains("0.0.1"));
      QVERIFY(Updater::macUpdatedBundle().isEmpty());
    }
    QVERIFY(QDir(s.root)
                .entryList({QStringLiteral("zledger-mount-*"), QStringLiteral("zledger-mac-install-*")},
                           QDir::Dirs | QDir::NoDotAndDotDot)
                .isEmpty());
  }

  void linuxUpdaterNeverOpensPackageExternally() {
    const QString source = QString::fromUtf8(readTestFile(QStringLiteral(ZLEDGER_SOURCE_DIR "/app/Updater.cpp")));
    QVERIFY(!source.isEmpty());
    // The macOS fallback opens the verified disk image for a manual install.
    const qsizetype macBegin = source.indexOf(QStringLiteral("void Updater::showMacFallback("));
    QVERIFY(macBegin >= 0);
    const qsizetype macEnd = source.indexOf(QStringLiteral("void Updater::installMac("), macBegin);
    QVERIFY(macEnd > macBegin);
    const QString mac = source.mid(macBegin, macEnd - macBegin);
    QCOMPARE(mac.count(QStringLiteral("QDesktopServices::openUrl")), 1);
    QString rest = source;
    rest.remove(macBegin, macEnd - macBegin);
    // The only remaining external-open call reveals the containing folder.
    QCOMPARE(rest.count(QStringLiteral("openUrl")), 1);
    QVERIFY(rest.contains(QStringLiteral("QDesktopServices::openUrl(QUrl::fromLocalFile(folder.absoluteFilePath()))")));

    // No application source launches xdg-open, gio, or another desktop handler
    // for update packages.
    const QDir app(QStringLiteral(ZLEDGER_SOURCE_DIR "/app"));
    for (const QString &file : app.entryList({QStringLiteral("*.cpp"), QStringLiteral("*.hpp")}, QDir::Files)) {
      const QString text = QString::fromUtf8(readTestFile(app.filePath(file)));
      QVERIFY2(!text.contains(QStringLiteral("xdg-open")), qPrintable(file));
      if (file != QLatin1String("Updater.cpp")) {
        QVERIFY2(!text.contains(QStringLiteral("QDesktopServices::openUrl")) ||
                     !text.contains(QStringLiteral(".deb")),
                 qPrintable(file));
      }
    }

    // A failed verification never starts the installer or opens anything.
    UpdateSession s;
    s.useLinuxTarget();
    QVERIFY(!s.run(QStringLiteral("1.0.0"), true));
    QVERIFY(s.fake.commands.isEmpty());
    QVERIFY(s.handler.opened.isEmpty());
  }

  void cleanupStaleTempDirsRemovesOnlyOldUpdateDirs() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString oldDir = root.filePath(QStringLiteral("zledger-update-old"));
    const QString activeDir = root.filePath(QStringLiteral("zledger-update-active"));
    const QString otherDir = root.filePath(QStringLiteral("other-temp-dir"));
    QVERIFY(QDir().mkpath(oldDir));
    QVERIFY(QDir().mkpath(activeDir));
    QVERIFY(QDir().mkpath(otherDir));

    const QDateTime now = QDateTime::currentDateTimeUtc();
    // Pretend "now" is 2 days later so oldDir/otherDir are stale, while activeDir is protected.
    Updater::cleanupStaleTempDirs(now.addDays(2), root.path(), activeDir);
    QVERIFY(!QDir(oldDir).exists());
    QVERIFY(QDir(activeDir).exists());
    QVERIFY(QDir(otherDir).exists());

    // Without activeDir protection, a fresh dir is not removed at current time.
    QVERIFY(QDir().mkpath(oldDir));
    Updater::cleanupStaleTempDirs(now, root.path());
    QVERIFY(QDir(oldDir).exists());
  }
};

QTEST_MAIN(TstUpdate)
#include "tst_update.moc"
