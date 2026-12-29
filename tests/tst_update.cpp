#include "Minisign.hpp"
#include "Update.hpp"
#include "Updater.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <sodium.h>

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
