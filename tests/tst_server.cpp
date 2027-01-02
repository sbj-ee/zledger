// zledgerd integration tests: a real server process on a temporary state
// directory, driven by a small HTTP/1.1 client. Synthetic data only.
#include "Backup.hpp"

#include <QDir>
#include <csignal>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QtTest>

namespace {

const QString kPassword = QStringLiteral("synthetic server password");
const QString kLogin = QStringLiteral("owner@example.com");

struct Reply {
  int status = 0;
  QJsonObject json;
  QJsonArray array;
  QByteArray raw;
};

quint16 freePort() {
  QTcpServer s;
  (void)s.listen(QHostAddress::LocalHost, 0);
  const quint16 p = s.serverPort();
  s.close();
  return p;
}

} // namespace

class TstServer : public QObject {
  Q_OBJECT

  QTemporaryDir m_dir;
  QProcess m_server;
  quint16 m_port = 0;
  QString m_state;
  QString m_token;
  qint64 m_account = 0;

  QString statePath(const QString &name) const { return QDir(m_state).filePath(name); }

  bool runTool(const QStringList &args, const QByteArray &stdinData = {}) {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), QStringList{QStringLiteral("--state-dir"), m_state} + args);
    if (!p.waitForStarted(5000))
      return false;
    if (!stdinData.isEmpty())
      p.write(stdinData);
    p.closeWriteChannel();
    if (!p.waitForFinished(60000))
      return false;
    if (p.exitCode() != 0)
      qWarning() << p.readAllStandardError();
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
  }

  QString pairingCode() {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), {QStringLiteral("--state-dir"), m_state, QStringLiteral("pair")});
    if (!p.waitForFinished(10000) || p.exitCode() != 0)
      return {};
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    const QString marker = QStringLiteral("Pairing code: ");
    const qsizetype i = out.indexOf(marker);
    if (i < 0)
      return {};
    return out.mid(i + marker.size()).split(' ').first().trimmed();
  }

  bool startServer(const QString &credentialDir = {}) {
    m_port = freePort();
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("CREDENTIALS_DIRECTORY"));
    if (!credentialDir.isEmpty())
      env.insert(QStringLiteral("CREDENTIALS_DIRECTORY"), credentialDir);
    m_server.setProcessEnvironment(env);
    m_server.start(QStringLiteral(ZLEDGERD_BINARY),
                   {QStringLiteral("--state-dir"), m_state, QStringLiteral("--port"), QString::number(m_port),
                    QStringLiteral("--allowed-login"), kLogin});
    if (!m_server.waitForStarted(5000))
      return false;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000) {
      Reply r = call("GET", "/v1/status");
      if (r.status == 200)
        return true;
      QTest::qWait(100);
    }
    return false;
  }

  void stopServer() {
    if (m_server.state() == QProcess::NotRunning)
      return;
    m_server.terminate();
    if (!m_server.waitForFinished(10000)) {
      m_server.kill();
      m_server.waitForFinished(5000);
    }
  }

  Reply call(const QByteArray &method, const QString &path, const QJsonObject &body = {},
             const QMap<QByteArray, QByteArray> &headers = {}, bool login = true, bool protocol = true,
             const QString &token = QString()) {
    Reply rep;
    QTcpSocket s;
    s.connectToHost(QHostAddress::LocalHost, m_port);
    if (!s.waitForConnected(5000))
      return rep;
    QByteArray req = method + " " + path.toUtf8() + " HTTP/1.1\r\nHost: localhost\r\n";
    if (login)
      req += "Tailscale-User-Login: " + kLogin.toUtf8() + "\r\n";
    if (protocol)
      req += "X-Zledger-Protocol: 1\r\n";
    const QString tok = token.isNull() ? m_token : token;
    if (!tok.isEmpty())
      req += "Authorization: Bearer " + tok.toUtf8() + "\r\n";
    for (auto it = headers.begin(); it != headers.end(); ++it)
      req += it.key() + ": " + it.value() + "\r\n";
    QByteArray payload;
    if (!body.isEmpty() || method == "POST" || method == "PUT") {
      payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
      req += "Content-Type: application/json\r\n";
    }
    req += "Content-Length: " + QByteArray::number(payload.size()) + "\r\nConnection: close\r\n\r\n" + payload;
    s.write(req);
    s.waitForBytesWritten(5000);
    QByteArray data;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 40000) {
      if (s.state() == QAbstractSocket::UnconnectedState && s.bytesAvailable() == 0)
        break;
      s.waitForReadyRead(200);
      data += s.readAll();
    }
    data += s.readAll();
    rep.raw = data;
    const qsizetype sp = data.indexOf(' ');
    if (sp > 0)
      rep.status = data.mid(sp + 1, 3).toInt();
    const qsizetype end = data.indexOf("\r\n\r\n");
    if (end >= 0) {
      const QJsonDocument doc = QJsonDocument::fromJson(data.mid(end + 4));
      rep.json = doc.object();
      rep.array = doc.array();
    }
    return rep;
  }

  Reply authed(const QByteArray &method, const QString &path, const QJsonObject &body = {},
               const QByteArray &ifMatch = {}) {
    QMap<QByteArray, QByteArray> h;
    if (!ifMatch.isEmpty())
      h.insert("If-Match", ifMatch);
    return call(method, path, body, h);
  }

private slots:
  void initTestCase() {
    QVERIFY(m_dir.isValid());
    m_state = m_dir.filePath("state");
    QVERIFY(QDir().mkpath(m_state));
    QVERIFY2(runTool({"init", "--password-stdin"}, kPassword.toUtf8() + "\n"), "init failed");
    QVERIFY(QFileInfo::exists(statePath("zledger.sqlite")));
  }

  void cleanupTestCase() { stopServer(); }

  void lockedWithoutCredential() {
    QVERIFY(startServer());
    Reply r = call("GET", "/v1/status");
    QCOMPARE(r.status, 200);
    QCOMPARE(r.json.value("locked").toBool(), true);
    QCOMPARE(r.json.value("protocol").toInt(), 1);
  }

  void identityAndProtocolAreChecked() {
    QCOMPARE(call("GET", "/v1/status", {}, {}, false).status, 403);
    QMap<QByteArray, QByteArray> other;
    other.insert("Tailscale-User-Login", "someone@example.com");
    QCOMPARE(call("GET", "/v1/status", {}, other, false).status, 403);
    QCOMPARE(call("POST", "/v1/pair", {}, {}, true, false).status, 400);
    QCOMPARE(call("GET", "/v1/snapshot", {}, {}, true, false).status, 400);
  }

  void pairingNeedsCodeAndPassword() {
    // No code issued yet.
    QCOMPARE(call("POST", "/v1/pair", {{"code", "x"}, {"device", "testdevice"}, {"password", kPassword}}).status, 403);
    const QString code = pairingCode();
    QVERIFY(!code.isEmpty());
    // Password missing.
    QCOMPARE(call("POST", "/v1/pair", {{"code", code}, {"device", "testdevice"}}).status, 400);
    // Wrong password does not consume the code.
    QCOMPARE(call("POST", "/v1/pair", {{"code", code}, {"device", "testdevice"}, {"password", "wrong password here"}})
                 .status,
             401);
    // Wrong code.
    QCOMPARE(call("POST", "/v1/pair", {{"code", "nope"}, {"device", "testdevice"}, {"password", kPassword}}).status,
             403);
    Reply ok = call("POST", "/v1/pair", {{"code", code}, {"device", "testdevice"}, {"password", kPassword}});
    QCOMPARE(ok.status, 201);
    m_token = ok.json.value("token").toString();
    QVERIFY(m_token.size() >= 40);
    // One use only.
    QCOMPARE(call("POST", "/v1/pair", {{"code", code}, {"device", "testdevice"}, {"password", kPassword}}).status, 403);
    // Pairing while locked unlocked the ledger with the password.
    QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), false);

    const QFileDevice::Permissions perms = QFileInfo(statePath("devices.json")).permissions();
    QVERIFY(!(perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther |
                       QFileDevice::WriteOther)));
    QFile f(statePath("devices.json"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY(!f.readAll().contains(m_token.toUtf8()));
  }

  void tokensAreRequired() {
    QCOMPARE(call("GET", "/v1/snapshot", {}, {}, true, true, QStringLiteral("")).status, 401);
    QCOMPARE(call("GET", "/v1/snapshot", {}, {}, true, true, QStringLiteral("not-a-token")).status, 401);
    QCOMPARE(authed("GET", "/v1/snapshot").status, 200);
  }

  void entriesConflictsAndPersistence() {
    Reply a = authed("POST", "/v1/accounts", {{"name", "Sample Checking"}, {"type", "bank"}, {"opening_date", "2026-01-01"}});
    QCOMPARE(a.status, 201);
    m_account = a.json.value("id").toInteger();
    QVERIFY(m_account > 0);

    Reply c = authed("POST", "/v1/entries/bank",
                     {{"account_id", m_account}, {"date", "2026-12-01"}, {"description", "Synthetic"},
                      {"amount_cents", -1234}});
    QCOMPARE(c.status, 201);
    const qint64 id = c.json.value("id").toInteger();
    QCOMPARE(c.json.value("version").toInteger(), 1);

    // Missing If-Match.
    QCOMPARE(authed("PUT", QStringLiteral("/v1/entries/bank/%1").arg(id), {{"amount_cents", -1300}}).status, 400);
    Reply u = authed("PUT", QStringLiteral("/v1/entries/bank/%1").arg(id), {{"amount_cents", -1300}}, "1");
    QCOMPARE(u.status, 200);
    QCOMPARE(u.json.value("version").toInteger(), 2);
    // Stale version: 409 with the current row.
    Reply stale = authed("PUT", QStringLiteral("/v1/entries/bank/%1").arg(id), {{"amount_cents", -1400}}, "1");
    QCOMPARE(stale.status, 409);
    QCOMPARE(stale.json.value("current").toObject().value("amount_cents").toInteger(), -1300);
    QCOMPARE(authed("DELETE", QStringLiteral("/v1/entries/bank/%1").arg(id), {}, "1").status, 409);

    // History records the device.
    Reply h = authed("GET", QStringLiteral("/v1/history/bank/%1").arg(id));
    QCOMPARE(h.status, 200);
    QVERIFY(!h.array.isEmpty());
    QCOMPARE(h.array.first().toObject().value("device").toString(), QStringLiteral("testdevice"));

    // The change is on disk before the response: stop hard enough that no
    // shutdown save runs, then restart and read it back.
    const qint64 rev = call("GET", "/v1/status").json.value("revision").toInteger();
    m_server.kill();
    QVERIFY(m_server.waitForFinished(5000));
    QVERIFY(startServer());
    QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), true);
    Reply un = authed("POST", "/v1/unlock", {{"password", "wrong password here"}});
    QCOMPARE(un.status, 401);
    un = authed("POST", "/v1/unlock", {{"password", kPassword}});
    QCOMPARE(un.status, 200);
    Reply g = authed("GET", QStringLiteral("/v1/entries/bank/%1").arg(id));
    QCOMPARE(g.status, 200);
    QCOMPARE(g.json.value("amount_cents").toInteger(), -1300);
    QCOMPARE(call("GET", "/v1/status").json.value("revision").toInteger(), rev);
  }

  void longPollWakesOnChange() {
    const qint64 rev = call("GET", "/v1/status").json.value("revision").toInteger();
    Reply none = authed("GET", QStringLiteral("/v1/changes?since=%1&wait=0").arg(rev));
    QCOMPARE(none.status, 200);
    QCOMPARE(none.json.value("changes").toArray().size(), 0);

    // Make the change from a separate process-like flow: a second thread is
    // not needed if the request is sent from the event loop, so use a
    // non-blocking socket for the long poll and send the change meanwhile.
    QTcpSocket poll;
    poll.connectToHost(QHostAddress::LocalHost, m_port);
    QVERIFY(poll.waitForConnected(5000));
    poll.write("GET /v1/changes?since=" + QByteArray::number(rev) +
              " HTTP/1.1\r\nHost: localhost\r\nTailscale-User-Login: owner@example.com\r\n"
              "X-Zledger-Protocol: 1\r\nAuthorization: Bearer " + m_token.toUtf8() +
              "\r\nConnection: close\r\n\r\n");
    QVERIFY(poll.waitForBytesWritten(5000));
    QTest::qWait(500);
    {
      Reply c = authed("POST", "/v1/entries/bank",
                       {{"account_id", m_account}, {"date", "2026-12-02"}, {"description", "Second"},
                        {"amount_cents", 5000}});
      QCOMPARE(c.status, 201);
    }
    QElapsedTimer t;
    t.start();
    QByteArray data;
    while (t.elapsed() < 20000 && poll.state() != QAbstractSocket::UnconnectedState) {
      poll.waitForReadyRead(200);
      data += poll.readAll();
    }
    data += poll.readAll();
    Reply r;
    r.status = data.mid(data.indexOf(' ') + 1, 3).toInt();
    r.json = QJsonDocument::fromJson(data.mid(data.indexOf("\r\n\r\n") + 4)).object();
    QCOMPARE(r.status, 200);
    QVERIFY(t.elapsed() < 20000);
    QCOMPARE(r.json.value("changes").toArray().size(), 1);
    QCOMPARE(r.json.value("changes").toArray().first().toObject().value("table").toString(),
             QStringLiteral("bank_entries"));
  }

  void reconcileRunsOnTheServer() {
    // Collect the account's entries and clear them.
    Reply snap = authed("GET", "/v1/snapshot");
    QCOMPARE(snap.status, 200);
    QJsonArray ids;
    qint64 clearedSum = 0;
    for (const auto &v : snap.json.value("bank_entries").toArray()) {
      const QJsonObject e = v.toObject();
      if (e.value("account_id").toInteger() != m_account)
        continue;
      Reply u = authed("PUT", QStringLiteral("/v1/entries/bank/%1").arg(e.value("id").toInteger()), {{"cleared", true}},
                       QByteArray::number(e.value("version").toInteger()));
      QCOMPARE(u.status, 200);
      ids.append(e.value("id"));
      clearedSum += e.value("amount_cents").toInteger();
    }
    QCOMPARE(ids.size(), 2);
    const qint64 rev = call("GET", "/v1/status").json.value("revision").toInteger();
    const QString path = QStringLiteral("/v1/accounts/%1/reconcile").arg(m_account);

    // Difference not zero.
    Reply r = authed("POST", path, {{"statement_date", "2026-12-31"}, {"statement_balance_cents", clearedSum + 1},
                                    {"entry_ids", ids}, {"revision", rev}});
    QCOMPARE(r.status, 400);
    // Stale revision.
    r = authed("POST", path, {{"statement_date", "2026-12-31"}, {"statement_balance_cents", clearedSum},
                              {"entry_ids", ids}, {"revision", rev - 1}});
    QCOMPARE(r.status, 409);
    // Entry list differs from the cleared entries.
    QJsonArray partial;
    partial.append(ids.first());
    r = authed("POST", path, {{"statement_date", "2026-12-31"}, {"statement_balance_cents", clearedSum},
                              {"entry_ids", partial}, {"revision", rev}});
    QCOMPARE(r.status, 409);
    // Correct.
    r = authed("POST", path, {{"statement_date", "2026-12-31"}, {"statement_balance_cents", clearedSum},
                              {"entry_ids", ids}, {"revision", rev}});
    QCOMPARE(r.status, 200);
    snap = authed("GET", "/v1/snapshot");
    for (const auto &v : snap.json.value("bank_entries").toArray())
      QCOMPARE(v.toObject().value("reconciled").toBool(), true);
    QCOMPARE(snap.json.value("reconcile_history").toArray().size(), 1);
  }

  void holdingsTransfersAndQuotes() {
    QCOMPARE(authed("GET", "/v1/holdings").status, 200);
    QCOMPARE(authed("GET", "/v1/transfers").status, 200);
    QCOMPARE(authed("GET", "/v1/quotes").status, 200);
    QCOMPARE(authed("GET", "/v1/holdings/999").status, 404);
    Reply snap = authed("GET", "/v1/snapshot");
    QVERIFY(snap.json.contains("transfers"));
    QVERIFY(snap.json.contains("quotes"));
  }

  void brokerageHoldingEdit() {
    Reply a = authed("POST", "/v1/accounts", {{"name", "Sample Brokerage"}, {"type", "brokerage"}});
    QCOMPARE(a.status, 201);
    const qint64 acct = a.json.value("id").toInteger();
    Reply c = authed("POST", "/v1/entries/brokerage",
                     {{"account_id", acct}, {"date", "2026-12-03"}, {"type", "buy"}, {"symbol", "ZZZZ"},
                      {"shares_e6", 1000000}, {"cost_basis_cents", 10000}});
    QCOMPARE(c.status, 201);
    Reply hs = authed("GET", "/v1/holdings");
    QCOMPARE(hs.array.size(), 1);
    const QJsonObject h = hs.array.first().toObject();
    const QString path = QStringLiteral("/v1/holdings/%1").arg(h.value("id").toInteger());
    const QByteArray v = QByteArray::number(h.value("version").toInteger());
    Reply u = authed("PUT", path, {{"name", "Sample Holding"}, {"manual_price", true}, {"manual_price_e4", 123400}}, v);
    QCOMPARE(u.status, 200);
    QCOMPARE(u.json.value("name").toString(), QStringLiteral("Sample Holding"));
    QCOMPARE(authed("PUT", path, {{"name", "Again"}}, v).status, 409);
  }

  void backupWritesToServerBackupsDir() {
    QCOMPARE(authed("POST", "/v1/backup").status, 200);
    const QString dir = statePath("backups");
    const QFile::Permissions perms = QFileInfo(dir).permissions();
    QVERIFY((perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                      QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0);
    const QStringList files = QDir(dir).entryList({"*.zledger-backup"}, QDir::Files);
    QVERIFY(!files.isEmpty());

    // Open and summarize the server snapshot with the ledger password.
    auto opened = zledger::Backup::openBackup(QDir(dir).filePath(files.first()), kPassword);
    QCOMPARE(opened.reason, zledger::Backup::Reason::Ok);
    zledger::Backup::Summary summary;
    QString err;
    QVERIFY2(zledger::Backup::summarize(opened, &summary, &err), qPrintable(err));
    QVERIFY(summary.accounts >= 1);
    opened.wipe();
  }

  void downloadBackupEndpointAndSigusr1() {
    // Unauthenticated request is refused.
    QCOMPARE(call("GET", "/v1/backup", {}, {}, true, true, QStringLiteral("")).status, 401);

    // Authenticated request returns a valid, encrypted, restorable ZLBACK01 image.
    Reply r = authed("GET", "/v1/backup");
    QCOMPARE(r.status, 200);
    const qsizetype bodySep = r.raw.indexOf("\r\n\r\n");
    QVERIFY(bodySep > 0);
    QVERIFY(r.raw.left(bodySep).contains("Content-Type: application/octet-stream"));
    const QByteArray bytes = r.raw.mid(bodySep + 4);
    QVERIFY(zledger::Backup::isBackupImage(bytes));

    const QString dlDir = m_dir.filePath("downloaded-backups");
    QString writtenPath, writeErr;
    QVERIFY2(zledger::Backup::writeBackupBytes(bytes, dlDir, QDateTime::currentDateTime(), QString(), &writtenPath, &writeErr),
             qPrintable(writeErr));
    auto opened = zledger::Backup::openBackup(writtenPath, kPassword);
    QCOMPARE(opened.reason, zledger::Backup::Reason::Ok);
    zledger::Backup::Summary summary;
    QString sumErr;
    QVERIFY2(zledger::Backup::summarize(opened, &summary, &sumErr), qPrintable(sumErr));
    QVERIFY(summary.accounts >= 1);
    opened.wipe();

    // SIGUSR1 triggers an immediate rotating snapshot into backups (pruned to newest for today).
    const QString dir = statePath("backups");
    const QStringList beforeFiles = QDir(dir).entryList({"*.zledger-backup"}, QDir::Files, QDir::Name);
    QTest::qWait(20);
    QCOMPARE(::kill(static_cast<pid_t>(m_server.processId()), SIGUSR1), 0);
    QTRY_VERIFY_WITH_TIMEOUT(QDir(dir).entryList({"*.zledger-backup"}, QDir::Files, QDir::Name) != beforeFiles, 5000);
    QVERIFY(!QDir(dir).entryList({"*.zledger-backup"}, QDir::Files).isEmpty());

    // Retention pruning keeps 30 daily + 12 monthly backups.
    const QString pruneDir = m_dir.filePath("prune-test");
    QVERIFY(QDir().mkpath(pruneDir));
    const QDateTime nowLocal(QDate(2027, 1, 2), QTime(12, 0));
    for (int d = 0; d < 40; ++d) {
      const QDateTime dt = nowLocal.addDays(-d);
      QFile f(QDir(pruneDir).filePath(zledger::Backup::fileName(dt)));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(bytes);
    }
    for (int m = 1; m <= 14; ++m) {
      const QDateTime dt(QDate(2027, 1, 15).addMonths(-m), QTime(12, 0));
      QFile f(QDir(pruneDir).filePath(zledger::Backup::fileName(dt)));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(bytes);
    }
    const int removed = zledger::Backup::prune(pruneDir, nowLocal);
    QVERIFY(removed > 0);
    const QStringList kept = QDir(pruneDir).entryList({"*.zledger-backup"}, QDir::Files);
    QVERIFY(kept.size() >= 30);
    QVERIFY(kept.size() <= 42);
  }

  void credentialUnlocksAtStart() {
    stopServer();
    const QString creds = m_dir.filePath("creds");
    QVERIFY(QDir().mkpath(creds));
    QFile f(QDir(creds).filePath("zledger-password"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(kPassword.toUtf8() + "\n");
    f.close();
    QVERIFY(startServer(creds));
    QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), false);
    QVERIFY(!m_server.readAllStandardError().contains(kPassword.toUtf8()));
    stopServer();

    // A wrong credential leaves the server locked.
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("not the password\n");
    f.close();
    QVERIFY(startServer(creds));
    QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), true);
    stopServer();

    // A missing or empty credential (systemd's empty fallback) leaves the
    // server locked, logs why, and still lets a paired client unlock it.
    for (int mode = 0; mode < 3; ++mode) {
      QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
      if (mode == 0)
        f.write("\n");
      f.close();
      if (mode == 1)
        QVERIFY(f.remove());
      QVERIFY(startServer(mode == 2 ? QString() : creds));
      QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), true);
      QVERIFY(m_server.readAllStandardError().contains("systemd credential zledger-password is missing"));
      QCOMPARE(authed("POST", "/v1/unlock", {{"password", kPassword}}).status, 200);
      QCOMPARE(call("GET", "/v1/status").json.value("locked").toBool(), false);
      stopServer();
    }
    QVERIFY(startServer());
  }

  void revokedDeviceIsRefused() {
    stopServer();
    QVERIFY(startServer());
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), {QStringLiteral("--state-dir"), m_state, QStringLiteral("devices")});
    QVERIFY(p.waitForFinished(5000));
    const QString id = QString::fromUtf8(p.readAllStandardOutput()).split(' ').first().trimmed();
    QVERIFY(!id.isEmpty());
    QVERIFY(runTool({"revoke", id}));
    QCOMPARE(authed("GET", "/v1/snapshot").status, 401);
  }

  void listensOnLoopbackOnly() {
    // The listening socket is bound to 127.0.0.1: check via /proc if present.
    QFile f(QStringLiteral("/proc/%1/net/tcp").arg(m_server.processId()));
    if (!f.open(QIODevice::ReadOnly))
      QSKIP("no /proc");
    const QString portHex = QStringLiteral("%1").arg(m_port, 4, 16, QLatin1Char('0')).toUpper();
    bool found = false;
    for (const QByteArray &line : f.readAll().split('\n')) {
      const QList<QByteArray> cols = line.simplified().split(' ');
      if (cols.size() > 3 && cols[1].endsWith(":" + portHex.toLatin1()) && cols[3] == "0A") {
        found = true;
        QCOMPARE(cols[1].left(8), QByteArray("0100007F"));
      }
    }
    QVERIFY(found);
  }
};

QTEST_GUILESS_MAIN(TstServer)
#include "tst_server.moc"
