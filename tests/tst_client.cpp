// Client tests for the shared server: ServerClient and the encrypted offline
// cache against a real zledgerd on a temporary state directory. Synthetic data.
#include "Database.hpp"
#include "ServerClient.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QtTest>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic client password");
const QString kLogin = QStringLiteral("owner@example.com");
} // namespace

class TstClient : public QObject {
  Q_OBJECT
  QTemporaryDir m_dir;
  QProcess m_server;
  QString m_state;
  quint16 m_port = 0;
  QString m_token;

  bool tool(const QStringList &args, const QByteArray &in = {}) {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), QStringList{QStringLiteral("--state-dir"), m_state} + args);
    if (!p.waitForStarted(5000))
      return false;
    if (!in.isEmpty())
      p.write(in);
    p.closeWriteChannel();
    return p.waitForFinished(60000) && p.exitCode() == 0;
  }

  QString pairingCode() {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), {QStringLiteral("--state-dir"), m_state, QStringLiteral("pair")});
    if (!p.waitForFinished(10000))
      return {};
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    const QString marker = QStringLiteral("Pairing code: ");
    return out.mid(out.indexOf(marker) + marker.size()).split(' ').first().trimmed();
  }

  std::unique_ptr<ServerClient> client() {
    auto c = std::make_unique<ServerClient>(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_port)));
    c->setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    c->setToken(m_token);
    return c;
  }

private slots:
  void initTestCase() {
    QVERIFY(m_dir.isValid());
    m_state = m_dir.filePath("state");
    QVERIFY(QDir().mkpath(m_state));
    QVERIFY(tool({"init", "--password-stdin"}, kPassword.toUtf8() + "\n"));
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
    m_port = probe.serverPort();
    probe.close();
    m_server.start(QStringLiteral(ZLEDGERD_BINARY),
                   {QStringLiteral("--state-dir"), m_state, QStringLiteral("--port"), QString::number(m_port),
                    QStringLiteral("--allowed-login"), kLogin});
    QVERIFY(m_server.waitForStarted(5000));
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000 && !client()->status().reached())
      QTest::qWait(100);
    QVERIFY(client()->status().reached());
  }

  void cleanupTestCase() {
    m_server.terminate();
    if (!m_server.waitForFinished(10000))
      m_server.kill();
  }

  void statusReportsProtocolAndLocked() {
    ServerReply r = client()->status();
    QCOMPARE(r.status, 200);
    QCOMPARE(r.object.value("protocol").toInt(), kClientProtocolVersion);
    QCOMPARE(r.object.value("locked").toBool(), true);
  }

  void pairingNeedsPasswordAndStoresToken() {
    auto c = client();
    const QString code = pairingCode();
    QVERIFY(!code.isEmpty());
    ServerReply bad = c->pair(code, QStringLiteral("clientbox"), QStringLiteral("wrong password here"));
    QCOMPARE(bad.status, 401);
    QVERIFY(c->token().isEmpty());
    ServerReply ok = c->pair(code, QStringLiteral("clientbox"), kPassword);
    QCOMPARE(ok.status, 201);
    QVERIFY(!c->token().isEmpty());
    m_token = c->token();
    // Pairing with the password unlocked the server.
    QCOMPARE(c->status().object.value("locked").toBool(), false);
  }

  void unreachableServerIsReported() {
    ServerClient c(QUrl(QStringLiteral("http://127.0.0.1:9")));
    c.setTimeoutMs(3000);
    ServerReply r = c.status();
    QVERIFY(!r.reached());
    QVERIFY(!r.error.isEmpty());
  }

  void snapshotRoundTripsThroughEncryptedCache() {
    auto c = client();
    ServerReply a = c->request("POST", "/v1/accounts",
                               {{"name", "Sample Checking"}, {"type", "bank"}, {"opening_date", "2026-01-01"}});
    QCOMPARE(a.status, 201);
    const qint64 acct = a.object.value("id").toInteger();
    ServerReply e = c->request("POST", "/v1/entries/bank",
                               {{"account_id", acct}, {"date", "2026-12-05"}, {"description", "Synthetic cache"},
                                {"amount_cents", -4321}});
    QCOMPARE(e.status, 201);
    ServerReply b = c->request("POST", "/v1/accounts", {{"name", "Sample Brokerage"}, {"type", "brokerage"}});
    QCOMPARE(b.status, 201);
    ServerReply be = c->request("POST", "/v1/entries/brokerage",
                                {{"account_id", b.object.value("id").toInteger()}, {"date", "2026-12-06"},
                                 {"type", "buy"}, {"symbol", "ZZZZ"}, {"shares_e6", 2000000},
                                 {"cost_basis_cents", 5000}});
    QCOMPARE(be.status, 201);

    ServerReply snap = c->snapshot();
    QCOMPARE(snap.status, 200);
    const QString path = m_dir.filePath("zledger-cache.zlcache");
    QString error;
    QVERIFY2(OfflineCache::write(snap.object, kPassword, path, &error), qPrintable(error));
    const QFileDevice::Permissions perms = QFileInfo(path).permissions();
    QVERIFY(!(perms & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup)));

    // Encrypted: the description is not on disk in the clear.
    QFile f(path);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray bytes = f.readAll();
    QVERIFY(bytes.startsWith("ZLEDGER1"));
    QVERIFY(!bytes.contains("Synthetic cache"));

    // Wrong password fails.
    Database wrong;
    QVERIFY(!OfflineCache::open(wrong, path, QStringLiteral("wrong password here"), nullptr, &error));

    Database cache;
    QString takenAt;
    QVERIFY2(OfflineCache::open(cache, path, kPassword, &takenAt, &error), qPrintable(error));
    QVERIFY(QDateTime::fromString(takenAt, Qt::ISODate).isValid());
    QCOMPARE(cache.accounts().size(), 2);
    const auto entries = cache.bankEntries(acct);
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().description, QStringLiteral("Synthetic cache"));
    QCOMPARE(entries.first().amount, -4321);
    QCOMPARE(cache.securities().size(), 1);
    QCOMPARE(cache.setting(QLatin1String(OfflineCache::kRevisionSetting)).toLongLong(),
             snap.object.value("revision").toInteger());

    // Read-only: closing never writes, and the file is unchanged.
    cache.close();
    QFile g(path);
    QVERIFY(g.open(QIODevice::ReadOnly));
    QCOMPARE(g.readAll(), bytes);
    QVERIFY(!QFileInfo::exists(path + ".lock"));

    // Replacing the cache works.
    QVERIFY2(OfflineCache::write(snap.object, kPassword, path, &error), qPrintable(error));
  }

  void conflictsAndChanges() {
    auto c = client();
    ServerReply snap = c->snapshot();
    qint64 id = 0, version = 0;
    for (const auto &v : snap.object.value("bank_entries").toArray()) {
      id = v.toObject().value("id").toInteger();
      version = v.toObject().value("version").toInteger();
    }
    QVERIFY(id > 0);
    const QString path = QStringLiteral("/v1/entries/bank/%1").arg(id);
    QCOMPARE(c->request("PUT", path, {{"notes", "first"}}, QByteArray::number(version)).status, 200);
    ServerReply stale = c->request("PUT", path, {{"notes", "second"}}, QByteArray::number(version));
    QCOMPARE(stale.status, 409);
    QCOMPARE(stale.object.value("current").toObject().value("notes").toString(), QStringLiteral("first"));
    const qint64 rev = c->status().object.value("revision").toInteger();
    ServerReply ch = c->changes(rev, false);
    QCOMPARE(ch.status, 200);
    QCOMPARE(ch.object.value("changes").toArray().size(), 0);
    ServerReply old = c->changes(0, false);
    QVERIFY(old.object.value("changes").toArray().size() > 0);
  }
};

QTEST_GUILESS_MAIN(TstClient)
#include "tst_client.moc"
