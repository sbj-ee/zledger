// zledgerd: the shared zledger server. Headless; links zledger_core.
//
// Listens on 127.0.0.1 only, behind tailscale serve, which terminates TLS
// and adds the Tailscale identity headers. Speaks HTTP/1.1 with JSON bodies
// under /v1/.
#include "Auth.hpp"
#include "Backup.hpp"
#include "Database.hpp"
#include "Model.hpp"
#include "Reconcile.hpp"
#include "version.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QSocketNotifier>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextStream>
#include <QTimer>
#include <QUrl>
#include <QUuid>

#include <sodium.h>

#include <csignal>
#include <cstdio>

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
#endif

using namespace zledger;

namespace {

QTextStream &out() {
  static QTextStream s(stdout);
  return s;
}
QTextStream &err() {
  static QTextStream s(stderr);
  return s;
}

constexpr int kProtocolVersion = 1;
constexpr qint64 kMaxBody = 8 * 1024 * 1024;
constexpr qint64 kPairingLifetimeSecs = 600;

QString randomToken(int bytes = 32) {
  QByteArray b(bytes, Qt::Uninitialized);
  randombytes_buf(b.data(), static_cast<size_t>(bytes));
  return QString::fromLatin1(b.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QString sha256Hex(const QString &s) {
  return QString::fromLatin1(QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString nowIso() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }

struct Device {
  QString id;
  QString name;
  QString tokenHash;
  QString created;
  bool revoked = false;
};

struct Request {
  QByteArray method;
  QString path;
  QMap<QString, QString> query;
  QMap<QByteArray, QByteArray> headers; // lower-case names
  QByteArray body;
  QJsonObject json;
};

struct Response {
  int status = 200;
  QJsonObject json;
  QJsonArray array{};
  bool isArray = false;
  QByteArray rawBody{};
  QByteArray contentType{};
};

Response errorResponse(int status, const QString &code, const QString &message) {
  Response r;
  r.status = status;
  r.json = QJsonObject{{"error", code}, {"message", message}};
  return r;
}

QByteArray reason(int status) {
  switch (status) {
  case 200: return "OK";
  case 201: return "Created";
  case 400: return "Bad Request";
  case 401: return "Unauthorized";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 405: return "Method Not Allowed";
  case 409: return "Conflict";
  case 413: return "Payload Too Large";
  case 423: return "Locked";
  case 429: return "Too Many Requests";
  case 500: return "Internal Server Error";
  }
  return "OK";
}

class Server : public QTcpServer {
public:
  struct Options {
    QString stateDir;
    QString ledgerPath;
    QString backupDir;
    quint16 port = 8789;
    QString allowedLogin;
    // Optional hardening: when set, requests must carry this capability in
    // the Tailscale-App-Capabilities header that tailscale serve forwards.
    QString requiredCapability;
    bool requireIdentity = true;
    QString credentialName = QStringLiteral("zledger-password");
  };

  explicit Server(Options o) : m_opt(std::move(o)) {}

  bool init(QString *error) {
    if (!QDir().mkpath(m_opt.stateDir)) {
      *error = QStringLiteral("cannot create state directory");
      return false;
    }
    QFile::setPermissions(m_opt.stateDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    loadDevices();
    loadRevision();
    const QString creds = qEnvironmentVariable("CREDENTIALS_DIRECTORY");
    QByteArray pw;
    if (!creds.isEmpty()) {
      QFile f(QDir(creds).filePath(m_opt.credentialName));
      if (f.open(QIODevice::ReadOnly)) {
        pw = f.readAll();
        f.close();
        while (pw.endsWith('\n') || pw.endsWith('\r'))
          pw.chop(1);
      }
    }
    if (pw.isEmpty()) {
      err() << "zledgerd: ERROR: systemd credential " << m_opt.credentialName
            << " is missing, empty, or unreadable. Create the encrypted credential at "
               "/etc/credstore.encrypted/" << m_opt.credentialName
            << " with systemd-creds encrypt (see docs/server.md) and restart zledgerd for automatic unlock. "
               "Starting locked; waiting for a client to unlock\n";
    } else {
      QString password = QString::fromUtf8(pw);
      sodium_memzero(pw.data(), static_cast<size_t>(pw.size()));
      QString why;
      if (unlock(password, QString(), &why))
        err() << "zledgerd: unlocked with the systemd credential\n";
      else
        err() << "zledgerd: the systemd credential did not unlock the ledger: " << why
              << "; waiting for a client to unlock\n";
      password.fill(QChar(0));
    }
    if (!m_unlocked)
      err() << "zledgerd: ledger is locked; waiting for a client to unlock\n";

    err().flush();

    auto *backupTimer = new QTimer(this);
    backupTimer->setInterval(60 * 60 * 1000);
    connect(backupTimer, &QTimer::timeout, this, [this] { dailyBackupIfDue(); });
    backupTimer->start();
    return true;
  }

  void shutdown() {
    if (m_unlocked) {
      QString e;
      writeBackup(&e);
      m_db.save(true);
      m_db.close();
    }
  }

  void triggerBackup() {
    if (!m_unlocked) {
      err() << "zledgerd: backup skipped: ledger is locked\n";
      err().flush();
      return;
    }
    QString e;
    if (!writeBackup(&e)) {
      err() << "zledgerd: backup failed: " << e << "\n";
      err().flush();
    }
  }

protected:
  void incomingConnection(qintptr handle) override {
    auto *s = new QTcpSocket(this);
    s->setSocketDescriptor(handle);
    m_buffers.insert(s, QByteArray());
    connect(s, &QTcpSocket::readyRead, this, [this, s] { onReadyRead(s); });
    connect(s, &QTcpSocket::disconnected, this, [this, s] {
      m_buffers.remove(s);
      m_waiters.removeIf([s](const Waiter &w) { return w.socket == s; });
      s->deleteLater();
    });
  }

private:
  struct Waiter {
    QPointer<QTcpSocket> socket;
    qint64 since = 0;
  };

  Options m_opt;
  Database m_db;
  bool m_unlocked = false;
  qint64 m_revision = 0;
  QVector<QJsonObject> m_changes;
  QVector<Device> m_devices;
  QMap<QTcpSocket *, QByteArray> m_buffers;
  QVector<Waiter> m_waiters;

  void loadDevices() {
    m_devices.clear();
    QFile f(devicesFile());
    if (!f.open(QIODevice::ReadOnly))
      return;
    const QJsonArray a = QJsonDocument::fromJson(f.readAll()).array();
    for (const auto &v : a) {
      const QJsonObject o = v.toObject();
      Device d;
      d.id = o.value("id").toString();
      d.name = o.value("name").toString();
      d.tokenHash = o.value("token_hash").toString();
      d.created = o.value("created").toString();
      d.revoked = o.value("revoked").toBool();
      m_devices.append(d);
    }
  }

  bool saveDevices() {
    QJsonArray a;
    for (const Device &d : m_devices)
      a.append(QJsonObject{{"id", d.id}, {"name", d.name}, {"token_hash", d.tokenHash}, {"created", d.created},
                           {"revoked", d.revoked}});
    return writePrivate(devicesFile(), QJsonDocument(a).toJson(QJsonDocument::Indented));
  }

  static bool writePrivate(const QString &path, const QByteArray &data) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
      return false;
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return f.write(data) == data.size();
  }

  QString pairingFile() const { return QDir(m_opt.stateDir).filePath(QStringLiteral("pairing.json")); }
  QString devicesFile() const { return QDir(m_opt.stateDir).filePath(QStringLiteral("devices.json")); }
  QString revisionFile() const { return QDir(m_opt.stateDir).filePath(QStringLiteral("revision")); }

  void loadRevision() {
    QFile f(revisionFile());
    if (f.open(QIODevice::ReadOnly))
      m_revision = f.readAll().trimmed().toLongLong();
  }

  void saveRevision() { writePrivate(revisionFile(), QByteArray::number(m_revision) + '\n'); }

  bool unlock(const QString &password, const QString &totp, QString *why) {
    if (m_unlocked)
      return true;
    if (!QFileInfo::exists(m_opt.ledgerPath)) {
      *why = QStringLiteral("no ledger on the server yet");
      return false;
    }
    m_db.attachEncryptedPath(m_opt.ledgerPath);
    AuthManager auth(m_db);
    const SignInResult r = auth.signIn(password, totp, QDateTime::currentSecsSinceEpoch());
    switch (r) {
    case SignInResult::Ok:
      m_unlocked = true;
      dailyBackupIfDue();
      return true;
    case SignInResult::TotpRequired:
      *why = QStringLiteral("authenticator code required");
      return false;
    case SignInResult::LockedOut:
      *why = QStringLiteral("too many failed attempts; try again later");
      return false;
    case SignInResult::WrongPassword:
    case SignInResult::WrongTotp:
      *why = QStringLiteral("wrong password");
      return false;
    default:
      *why = m_db.lastError().isEmpty() ? auth.lastError() : m_db.lastError();
      return false;
    }
  }

  // Verifies the ledger password for pairing. When the ledger is locked this
  // goes through sign-in, so the persisted lockout applies, and a correct
  // password unlocks the ledger. When it is unlocked, the stored password
  // hash is checked directly.
  bool checkPassword(const QString &password, const QString &totp, QString *why) {
    if (!m_unlocked)
      return unlock(password, totp, why);
    AuthManager auth(m_db);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (auth.lockedUntil() > now) {
      *why = QStringLiteral("too many failed attempts; try again later");
      return false;
    }
    QSqlQuery q(m_db.db());
    if (!q.exec(QStringLiteral("SELECT password_hash FROM auth_user WHERE id = 1")) || !q.next()) {
      *why = QStringLiteral("cannot read the password hash");
      return false;
    }
    if (!PasswordHasher::verify(q.value(0).toString(), password)) {
      // Count the failure through sign-in is not possible while unlocked
      // without side effects, so record it in the persisted lockout table.
      QSqlQuery u(m_db.db());
      u.prepare(QStringLiteral("UPDATE auth_lockout SET failed_attempts = failed_attempts + 1, last_failure_at = ? WHERE id = 1"));
      u.addBindValue(now);
      (void)u.exec();
      *why = QStringLiteral("wrong password");
      return false;
    }
    if (auth.totpEnabled()) {
      if (totp.trimmed().isEmpty()) {
        *why = QStringLiteral("authenticator code required");
        return false;
      }
      QSqlQuery t(m_db.db());
      if (!t.exec(QStringLiteral("SELECT totp_secret, totp_last_step FROM auth_user WHERE id = 1")) || !t.next()) {
        *why = QStringLiteral("cannot read the authenticator settings");
        return false;
      }
      const qint64 step = Totp::verify(t.value(0).toByteArray(), totp, now, t.value(1).toLongLong());
      if (step < 0) {
        QSqlQuery u(m_db.db());
        u.prepare(QStringLiteral("UPDATE auth_lockout SET failed_attempts = failed_attempts + 1, last_failure_at = ? WHERE id = 1"));
        u.addBindValue(now);
        (void)u.exec();
        *why = QStringLiteral("wrong authenticator code");
        return false;
      }
      QSqlQuery w(m_db.db());
      w.prepare(QStringLiteral("UPDATE auth_user SET totp_last_step = ? WHERE id = 1"));
      w.addBindValue(step);
      (void)w.exec();
    }
    return true;
  }

  bool writeBackup(QString *error) {
    if (!m_unlocked) {
      if (error)
        *error = QStringLiteral("the server ledger is locked");
      return false;
    }
    if (!QDir().mkpath(m_opt.backupDir)) {
      if (error)
        *error = QStringLiteral("could not create backup directory %1").arg(m_opt.backupDir);
      return false;
    }
    QFile::setPermissions(m_opt.backupDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QString written;
    if (!Backup::writeBackup(m_db, m_opt.backupDir, QDateTime::currentDateTime(), QLatin1String(kVersionString),
                             &written, error))
      return false;
    err() << "zledgerd: wrote backup " << written << "\n";
    err().flush();
    return true;
  }

  void dailyBackupIfDue() {
    if (!m_unlocked)
      return;
    if (!Backup::folderDailyBackupDue(m_opt.backupDir, QDateTime::currentDateTimeUtc()))
      return;
    QString e;
    if (!writeBackup(&e)) {
      err() << "zledgerd: backup failed: " << e << "\n";
      err().flush();
    }
  }

  void onReadyRead(QTcpSocket *s) {
    QByteArray &buf = m_buffers[s];
    buf += s->readAll();
    if (buf.size() > kMaxBody + 65536) {
      send(s, errorResponse(413, "too_large", "request too large"));
      return;
    }
    const qsizetype headEnd = buf.indexOf("\r\n\r\n");
    if (headEnd < 0)
      return;
    const QList<QByteArray> lines = buf.left(headEnd).split('\n');
    Request req;
    const QList<QByteArray> rl = lines.first().trimmed().split(' ');
    if (rl.size() < 2) {
      send(s, errorResponse(400, "bad_request", "bad request line"));
      return;
    }
    req.method = rl[0];
    const QString target = QString::fromUtf8(rl[1]);
    const qsizetype qm = target.indexOf('?');
    req.path = qm < 0 ? target : target.left(qm);
    if (qm >= 0) {
      for (const QString &kv : target.mid(qm + 1).split('&', Qt::SkipEmptyParts)) {
        const qsizetype eq = kv.indexOf('=');
        if (eq < 0)
          req.query.insert(kv, QString());
        else
          req.query.insert(kv.left(eq), QUrl::fromPercentEncoding(kv.mid(eq + 1).toUtf8()));
      }
    }
    for (qsizetype i = 1; i < lines.size(); ++i) {
      const QByteArray line = lines[i].trimmed();
      const qsizetype colon = line.indexOf(':');
      if (colon <= 0)
        continue;
      req.headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
    }
    const qint64 length = req.headers.value("content-length", "0").toLongLong();
    if (length > kMaxBody) {
      send(s, errorResponse(413, "too_large", "request too large"));
      return;
    }
    if (buf.size() < headEnd + 4 + length)
      return;
    req.body = buf.mid(headEnd + 4, length);
    m_buffers[s].clear();
    if (!req.body.isEmpty()) {
      QJsonParseError pe;
      const QJsonDocument doc = QJsonDocument::fromJson(req.body, &pe);
      if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        send(s, errorResponse(400, "bad_json", "body must be a JSON object"));
        return;
      }
      req.json = doc.object();
    }
    handle(s, req);
  }

  void send(QTcpSocket *s, const Response &r) {
    if (!s)
      return;
    const bool raw = !r.contentType.isEmpty();
    const QByteArray body = raw ? r.rawBody
                                : (r.isArray ? QJsonDocument(r.array).toJson(QJsonDocument::Compact)
                                             : QJsonDocument(r.json).toJson(QJsonDocument::Compact));
    QByteArray resp = "HTTP/1.1 " + QByteArray::number(r.status) + " " + reason(r.status) + "\r\n";
    resp += "Content-Type: " + (raw ? r.contentType : QByteArray("application/json")) + "\r\n";
    resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    resp += "Cache-Control: no-store\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    s->write(resp);
    s->disconnectFromHost();
  }

  bool identityOk(QTcpSocket *s, const Request &req) {
    if (!m_opt.requireIdentity)
      return true;
    const QString login = QString::fromUtf8(req.headers.value("tailscale-user-login"));
    if (!(s->peerAddress().isLoopback() && !login.isEmpty() &&
          (m_opt.allowedLogin.isEmpty() || login == m_opt.allowedLogin)))
      return false;
    if (!m_opt.requiredCapability.isEmpty()) {
      QByteArray caps = req.headers.value("tailscale-app-capabilities");
      // Serve may RFC 2047 "Q"-encode the JSON.
      if (caps.startsWith("=?utf-8?q?") && caps.endsWith("?=")) {
        QByteArray body = caps.mid(10, caps.size() - 12);
        QByteArray decoded;
        for (qsizetype i = 0; i < body.size(); ++i) {
          if (body[i] == '=' && i + 2 < body.size()) {
            decoded.append(static_cast<char>(body.mid(i + 1, 2).toInt(nullptr, 16)));
            i += 2;
          } else if (body[i] == '_') {
            decoded.append(' ');
          } else {
            decoded.append(body[i]);
          }
        }
        caps = decoded;
      }
      const QJsonObject o = QJsonDocument::fromJson(caps).object();
      if (!o.contains(m_opt.requiredCapability))
        return false;
    }
    return true;
  }

  // Protocol check: clients send X-Zledger-Protocol with the protocol major
  // version they speak. GET /v1/status answers without it so a client can
  // learn the server's protocol first.
  static bool protocolOk(const Request &req) {
    const QByteArray h = req.headers.value("x-zledger-protocol").trimmed();
    return !h.isEmpty() && h.toInt() == kProtocolVersion;
  }

  bool authorize(const Request &req, Device *device, Response *fail) {
    const QByteArray auth = req.headers.value("authorization");
    if (!auth.startsWith("Bearer ")) {
      *fail = errorResponse(401, "no_token", "device token required");
      return false;
    }
    const QString hash = sha256Hex(QString::fromUtf8(auth.mid(7).trimmed()));
    loadDevices();
    for (const Device &d : m_devices) {
      if (d.tokenHash == hash) {
        if (d.revoked) {
          *fail = errorResponse(401, "revoked", "this device was revoked");
          return false;
        }
        *device = d;
        return true;
      }
    }
    *fail = errorResponse(401, "bad_token", "unknown device token");
    return false;
  }

  void handle(QTcpSocket *s, const Request &req) {
    const QString p = req.path;
    const QByteArray m = req.method;

    if (!identityOk(s, req)) {
      send(s, errorResponse(403, "identity", "request is not from an allowed Tailscale user through tailscale serve"));
      return;
    }

    if (!(p == "/v1/status" && m == "GET") && !protocolOk(req)) {
      Response r = errorResponse(400, "protocol", "unsupported or missing client protocol version; update zledger");
      r.json.insert("protocol", kProtocolVersion);
      send(s, r);
      return;
    }

    if (p == "/v1/status" && m == "GET") {
      Response r;
      r.json = QJsonObject{{"server_version", QLatin1String(kVersionString)},
                           {"protocol", kProtocolVersion},
                           {"locked", !m_unlocked},
                           {"revision", m_revision},
                           {"schema", m_unlocked ? m_db.schemaVersion() : 0},
                           {"ledger_present", QFileInfo::exists(m_opt.ledgerPath)}};
      send(s, r);
      return;
    }

    if (p == "/v1/pair" && m == "POST") {
      send(s, pair(req));
      return;
    }

    Device dev;
    Response fail;
    if (!authorize(req, &dev, &fail)) {
      send(s, fail);
      return;
    }

    if (p == "/v1/unlock" && m == "POST") {
      if (!m_unlocked) {
        QString why;
        if (!unlock(req.json.value("password").toString(), req.json.value("totp").toString(), &why)) {
          Response r = errorResponse(why.contains("later") ? 429 : 401, "unlock_failed", why);
          if (why.contains("authenticator code required"))
            r.json.insert("totp_required", true);
          send(s, r);
          return;
        }
      }
      send(s, Response{200, QJsonObject{{"locked", false}, {"revision", m_revision}}});
      return;
    }

    if (!m_unlocked) {
      send(s, errorResponse(423, "locked", "the server ledger is locked"));
      return;
    }

    if (p == "/v1/snapshot" && m == "GET") {
      send(s, snapshot());
      return;
    }
    if (p == "/v1/changes" && m == "GET") {
      changes(s, req);
      return;
    }
    if (p == "/v1/backup" && m == "GET") {
      QByteArray bytes;
      QString e;
      if (!Backup::makeBackupBytes(m_db, QDateTime::currentDateTimeUtc(), QLatin1String(kVersionString), bytes, &e)) {
        send(s, errorResponse(500, "backup_failed", e));
        return;
      }
      Response r;
      r.status = 200;
      r.contentType = "application/octet-stream";
      r.rawBody = std::move(bytes);
      send(s, r);
      return;
    }
    if (p == "/v1/backup" && m == "POST") {
      QString e;
      if (!writeBackup(&e)) {
        send(s, errorResponse(500, "backup_failed", e));
        return;
      }
      send(s, Response{200, QJsonObject{{"ok", true}}});
      return;
    }
    if (p.startsWith("/v1/entries")) {
      send(s, entries(req, dev));
      return;
    }
    if (p.startsWith("/v1/accounts")) {
      send(s, accounts(req, dev));
      return;
    }
    if (p.startsWith("/v1/holdings")) {
      send(s, holdings(req, dev));
      return;
    }
    if (p == "/v1/price-history" && m == "POST") {
      send(s, postCloses(req, dev));
      return;
    }
    if (p == "/v1/quotes" && m == "POST") {
      send(s, postQuote(req, dev));
      return;
    }
    if (p.startsWith("/v1/settings")) {
      send(s, settings(req, dev));
      return;
    }
    if (p == "/v1/transfers" && m == "GET") {
      send(s, transfers());
      return;
    }
    if (p == "/v1/quotes" && m == "GET") {
      send(s, quotes());
      return;
    }
    if (p.startsWith("/v1/history")) {
      send(s, history(req));
      return;
    }
    send(s, errorResponse(404, "not_found", "no such endpoint"));
  }

  Response pair(const Request &req) {
    const QString code = req.json.value("code").toString().trimmed();
    const QString name = req.json.value("device").toString().trimmed();
    const QString password = req.json.value("password").toString();
    if (code.isEmpty() || name.isEmpty() || password.isEmpty())
      return errorResponse(400, "bad_request", "code, device and password are required");
    QFile f(pairingFile());
    if (!f.open(QIODevice::ReadOnly))
      return errorResponse(403, "no_pairing", "no pairing code is active");
    const QJsonObject pc = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    if (QDateTime::currentSecsSinceEpoch() > pc.value("expires").toInteger())
      return errorResponse(403, "expired", "the pairing code has expired");
    if (pc.value("code_hash").toString() != sha256Hex(code))
      return errorResponse(403, "bad_code", "wrong pairing code");
    QString why;
    if (!checkPassword(password, req.json.value("totp").toString(), &why)) {
      Response bad = errorResponse(why.contains("later") ? 429 : 401, "wrong_password", why);
      if (why.contains("authenticator code required"))
        bad.json.insert("totp_required", true);
      return bad;
    }
    QFile::remove(pairingFile());
    const QString token = randomToken();
    Device d;
    d.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    d.name = name;
    d.tokenHash = sha256Hex(token);
    d.created = nowIso();
    loadDevices();
    m_devices.append(d);
    if (!saveDevices())
      return errorResponse(500, "io", "cannot save devices");
    Response r;
    r.status = 201;
    r.json = QJsonObject{{"device_id", d.id}, {"device", d.name}, {"token", token}};
    return r;
  }

  static QJsonObject accountJson(Database &db, const Account &a) {
    return QJsonObject{{"id", a.id},
                       {"version", db.rowVersion("accounts", a.id)},
                       {"name", a.name},
                       {"type", accountTypeName(a.type)},
                       {"starting_balance_cents", a.startingBalance},
                       {"sort_order", a.sortOrder},
                       {"opening_date", a.openingDate.isValid() ? a.openingDate.toString(Qt::ISODate) : QString()}};
  }

  static QJsonObject bankJson(Database &db, const BankEntry &e) {
    return QJsonObject{{"id", e.id},
                       {"version", db.rowVersion("bank_entries", e.id)},
                       {"account_id", e.accountId},
                       {"date", e.date.toString(Qt::ISODate)},
                       {"type", e.type},
                       {"number", e.number},
                       {"description", e.description},
                       {"amount_cents", e.amount},
                       {"cleared", e.cleared},
                       {"reconciled", e.reconciled},
                       {"notes", e.notes},
                       {"category", e.category},
                       {"transfer_id", e.transferId ? QJsonValue(*e.transferId) : QJsonValue()}};
  }

  static QJsonObject brokerageJson(Database &db, const BrokerageEntry &e) {
    return QJsonObject{{"id", e.id},
                       {"version", db.rowVersion("brokerage_entries", e.id)},
                       {"account_id", e.accountId},
                       {"date", e.date.toString(Qt::ISODate)},
                       {"type", e.type},
                       {"description", e.description},
                       {"symbol", e.symbol},
                       {"security_id", e.securityId},
                       {"shares_e6", e.shares},
                       {"price_e4", e.pricePerShare ? QJsonValue(*e.pricePerShare) : QJsonValue()},
                       {"cost_basis_cents", e.costBasis},
                       {"fees_cents", e.fees},
                       {"cash_amount_cents", e.cashAmount ? QJsonValue(*e.cashAmount) : QJsonValue()},
                       {"notes", e.notes}};
  }

  Response snapshot() {
    QJsonArray accounts, bank, brokerage, holdings, reconciles;
    for (const Account &a : m_db.accounts()) {
      accounts.append(accountJson(m_db, a));
      if (usesBankEntries(a.type)) {
        for (const BankEntry &e : m_db.bankEntries(a.id))
          bank.append(bankJson(m_db, e));
      } else {
        for (const BrokerageEntry &e : m_db.brokerageEntries(a.id))
          brokerage.append(brokerageJson(m_db, e));
      }
      for (const ReconcileRecord &r : m_db.reconcileHistory(a.id))
        reconciles.append(QJsonObject{{"id", r.id},
                                      {"account_id", r.accountId},
                                      {"statement_date", r.statementDate.toString(Qt::ISODate)},
                                      {"ending_balance_cents", r.endingBalance},
                                      {"finished_at", r.finishedAt.toSecsSinceEpoch()}});
    }
    for (const Security &h : m_db.securities())
      holdings.append(QJsonObject{{"id", h.id},
                                  {"version", m_db.rowVersion("securities", h.id)},
                                  {"ticker", h.ticker},
                                  {"name", h.name},
                                  {"manual_price", h.manualPrice},
                                  {"manual_price_e4", h.manualPriceValue ? QJsonValue(*h.manualPriceValue) : QJsonValue()},
                                  {"manual_price_as_of",
                                   h.manualPriceAsOf.isValid() ? h.manualPriceAsOf.toString(Qt::ISODate) : QString()}});
    QJsonArray historyRows;
    {
      QSqlQuery hq(m_db.db());
      if (hq.exec(QStringLiteral("SELECT id, entry_id, account_id, account_name, entry_kind, change_type, changed_at, snapshot, device "
                                 "FROM entry_history ORDER BY id"))) {
        while (hq.next())
          historyRows.append(QJsonObject{{"id", hq.value(0).toLongLong()},
                                         {"entry_id", hq.value(1).toLongLong()},
                                         {"account_id", hq.value(2).toLongLong()},
                                         {"account_name", hq.value(3).toString()},
                                         {"entry_kind", hq.value(4).toString()},
                                         {"change_type", hq.value(5).toString()},
                                         {"changed_at", hq.value(6).toString()},
                                         {"snapshot", hq.value(7).toString()},
                                         {"device", hq.value(8).toString()}});
      }
    }
    QJsonArray closes;
    {
      QSqlQuery cq(m_db.db());
      if (cq.exec(QStringLiteral("SELECT symbol, price_date, close_e4 FROM price_history ORDER BY symbol, price_date")))
        while (cq.next())
          closes.append(QJsonObject{{"symbol", cq.value(0).toString()}, {"date", cq.value(1).toString()}, {"close_e4", cq.value(2).toLongLong()}});
    }
    Response tr = transfers();
    Response qt = quotes();
    Response r;
    r.json = QJsonObject{{"revision", m_revision}, {"schema", m_db.schemaVersion()},
                         {"taken_at", nowIso()},   {"accounts", accounts},
                         {"bank_entries", bank},   {"brokerage_entries", brokerage},
                         {"holdings", holdings},   {"reconcile_history", reconciles},
                         {"transfers", tr.array},     {"quotes", qt.array},
                         {"entry_history", historyRows},
                         {"price_history", closes},
                         {"settings", ledgerSettings()}};
    return r;
  }

  // Writes the encrypted ledger file before a mutating response is sent, so
  // durability never depends on the one-second autosave timer.
  bool persist(Response *fail) {
    if (m_db.save(true))
      return true;
    *fail = errorResponse(500, "save_failed", m_db.lastError());
    return false;
  }

  bool recordChange(const QString &kind, const QString &table, qint64 id, const QString &device, Response *fail) {
    if (!persist(fail))
      return false;
    ++m_revision;
    saveRevision();
    m_changes.append(QJsonObject{{"revision", m_revision}, {"change", kind}, {"table", table}, {"id", id},
                                 {"device", device}, {"at", nowIso()}});
    while (m_changes.size() > 1000)
      m_changes.removeFirst();
    const auto waiters = m_waiters;
    m_waiters.clear();
    for (const Waiter &w : waiters)
      if (w.socket)
        sendChanges(w.socket, w.since);
    return true;
  }

  void sendChanges(QTcpSocket *s, qint64 since) {
    QJsonArray arr;
    bool tooOld = false;
    if (since < m_revision) {
      if (m_changes.isEmpty())
        tooOld = true;
      else if (since < m_changes.first().value("revision").toInteger() - 1)
        tooOld = true;
    }
    for (const QJsonObject &c : m_changes)
      if (c.value("revision").toInteger() > since)
        arr.append(c);
    Response r;
    r.json = QJsonObject{{"revision", m_revision}, {"changes", arr}, {"snapshot_required", tooOld}};
    send(s, r);
  }

  void changes(QTcpSocket *s, const Request &req) {
    const qint64 since = req.query.value("since", "0").toLongLong();
    if (since >= m_revision && req.query.value("wait", "1") != "0") {
      Waiter w;
      w.socket = s;
      w.since = since;
      m_waiters.append(w);
      QPointer<QTcpSocket> guard(s);
      QTimer::singleShot(25000, this, [this, guard, since] {
        if (!guard)
          return;
        for (qsizetype i = 0; i < m_waiters.size(); ++i) {
          if (m_waiters[i].socket == guard) {
            m_waiters.remove(i);
            sendChanges(guard, since);
            return;
          }
        }
      });
      return;
    }
    sendChanges(s, since);
  }

  static bool ifMatch(const Request &req, qint64 current, Response *fail, const QJsonObject &currentRow) {
    const QByteArray h = req.headers.value("if-match");
    if (h.isEmpty()) {
      *fail = errorResponse(400, "if_match_required", "If-Match with the row version is required");
      return false;
    }
    if (h.trimmed().toLongLong() != current) {
      *fail = errorResponse(409, "conflict", "this row was changed by another device");
      fail->json.insert("current", currentRow);
      fail->json.insert("current_version", current);
      return false;
    }
    return true;
  }

  static BankEntry bankFromJson(const QJsonObject &o, BankEntry e) {
    if (o.contains("account_id")) e.accountId = o.value("account_id").toInteger();
    if (o.contains("date")) e.date = QDate::fromString(o.value("date").toString(), Qt::ISODate);
    if (o.contains("type")) e.type = o.value("type").toString();
    if (o.contains("number")) e.number = o.value("number").toString();
    if (o.contains("description")) e.description = o.value("description").toString();
    if (o.contains("amount_cents")) e.amount = o.value("amount_cents").toInteger();
    if (o.contains("cleared")) e.cleared = o.value("cleared").toBool();
    if (o.contains("reconciled")) e.reconciled = o.value("reconciled").toBool();
    if (o.contains("notes")) e.notes = o.value("notes").toString();
    if (o.contains("category")) e.category = o.value("category").toString();
    if (o.contains("transfer_id")) {
      if (o.value("transfer_id").isNull())
        e.transferId.reset();
      else
        e.transferId = o.value("transfer_id").toInteger();
    }
    return e;
  }

  static BrokerageEntry brokerageFromJson(const QJsonObject &o, BrokerageEntry e) {
    if (o.contains("account_id")) e.accountId = o.value("account_id").toInteger();
    if (o.contains("date")) e.date = QDate::fromString(o.value("date").toString(), Qt::ISODate);
    if (o.contains("type")) e.type = o.value("type").toString();
    if (o.contains("description")) e.description = o.value("description").toString();
    if (o.contains("symbol")) e.symbol = o.value("symbol").toString();
    if (o.contains("shares_e6")) e.shares = o.value("shares_e6").toInteger();
    if (o.contains("price_e4")) {
      if (o.value("price_e4").isNull())
        e.pricePerShare.reset();
      else
        e.pricePerShare = o.value("price_e4").toInteger();
    }
    if (o.contains("cost_basis_cents")) e.costBasis = o.value("cost_basis_cents").toInteger();
    if (o.contains("fees_cents")) e.fees = o.value("fees_cents").toInteger();
    if (o.contains("cash_amount_cents")) {
      if (o.value("cash_amount_cents").isNull())
        e.cashAmount.reset();
      else
        e.cashAmount = o.value("cash_amount_cents").toInteger();
    }
    if (o.contains("notes")) e.notes = o.value("notes").toString();
    return e;
  }

  Response entries(const Request &req, const Device &dev) {
    Response saved;
    const QStringList parts = req.path.split('/', Qt::SkipEmptyParts);
    if (parts.size() < 3)
      return errorResponse(404, "not_found", "no such endpoint");
    const QString kind = parts[2];
    const qint64 id = parts.size() >= 4 ? parts[3].toLongLong() : 0;
    if (kind != "bank" && kind != "brokerage")
      return errorResponse(404, "not_found", "entry kind must be bank or brokerage");
    m_db.setHistoryDevice(dev.name);

    if (req.method == "POST" && id == 0) {
      Response r;
      r.status = 201;
      if (kind == "bank") {
        const BankEntry e = bankFromJson(req.json, BankEntry{});
        if (!e.date.isValid())
          return errorResponse(400, "bad_request", "date is required");
        const auto newId = m_db.addBankEntry(e);
        if (!newId)
          return errorResponse(400, "rejected", m_db.lastError());
        if (!recordChange("create", "bank_entries", *newId, dev.name, &saved))
        return saved;
        r.json = bankJson(m_db, *m_db.bankEntry(*newId));
      } else {
        const BrokerageEntry e = brokerageFromJson(req.json, BrokerageEntry{});
        if (!e.date.isValid())
          return errorResponse(400, "bad_request", "date is required");
        const auto newId = m_db.addBrokerageEntry(e);
        if (!newId)
          return errorResponse(400, "rejected", m_db.lastError());
        if (!recordChange("create", "brokerage_entries", *newId, dev.name, &saved))
        return saved;
        r.json = brokerageJson(m_db, *m_db.brokerageEntry(*newId));
      }
      r.json.insert("revision", m_revision);
      return r;
    }
    if (id <= 0)
      return errorResponse(404, "not_found", "entry id required");

    const QString table = kind == "bank" ? "bank_entries" : "brokerage_entries";
    if (req.method == "GET") {
      if (kind == "bank") {
        const auto e = m_db.bankEntry(id);
        if (!e) return errorResponse(404, "not_found", "no such entry");
        return Response{200, bankJson(m_db, *e)};
      }
      const auto e = m_db.brokerageEntry(id);
      if (!e) return errorResponse(404, "not_found", "no such entry");
      return Response{200, brokerageJson(m_db, *e)};
    }

    if (req.method == "PUT" || req.method == "DELETE") {
      const qint64 current = m_db.rowVersion(table, id);
      if (current == 0)
        return errorResponse(409, "gone", "this entry no longer exists");
      Response fail;
      QJsonObject currentRow = kind == "bank" ? bankJson(m_db, *m_db.bankEntry(id))
                                              : brokerageJson(m_db, *m_db.brokerageEntry(id));
      if (!ifMatch(req, current, &fail, currentRow))
        return fail;
      if (req.method == "PUT") {
        if (kind == "bank") {
          const BankEntry e = bankFromJson(req.json, *m_db.bankEntry(id));
          if (!m_db.updateBankEntry(e))
            return errorResponse(400, "rejected", m_db.lastError());
        } else {
          const BrokerageEntry e = brokerageFromJson(req.json, *m_db.brokerageEntry(id));
          if (!m_db.updateBrokerageEntry(e))
            return errorResponse(400, "rejected", m_db.lastError());
        }
        if (!recordChange("update", table, id, dev.name, &saved))
          return saved;
        Response r;
        r.json = kind == "bank" ? bankJson(m_db, *m_db.bankEntry(id)) : brokerageJson(m_db, *m_db.brokerageEntry(id));
        r.json.insert("revision", m_revision);
        return r;
      }
      const bool ok = kind == "bank" ? m_db.deleteBankEntry(id) : m_db.deleteBrokerageEntry(id);
      if (!ok)
        return errorResponse(400, "rejected", m_db.lastError());
      if (!recordChange("delete", table, id, dev.name, &saved))
        return saved;
      return Response{200, QJsonObject{{"deleted", true}, {"revision", m_revision}}};
    }
    return errorResponse(405, "method", "method not allowed");
  }

  Response accounts(const Request &req, const Device &dev) {
    Response saved;
    const QStringList parts = req.path.split('/', Qt::SkipEmptyParts);
    m_db.setHistoryDevice(dev.name);
    if (parts.size() == 2 && req.method == "POST") {
      Account a;
      a.name = req.json.value("name").toString();
      a.type = accountTypeFromName(req.json.value("type").toString());
      a.startingBalance = req.json.value("starting_balance_cents").toInteger();
      a.openingDate = QDate::fromString(req.json.value("opening_date").toString(), Qt::ISODate);
      const auto id = m_db.addAccount(a);
      if (!id)
        return errorResponse(400, "rejected", m_db.lastError());
      if (!recordChange("create", "accounts", *id, dev.name, &saved))
        return saved;
      Response r;
      r.status = 201;
      r.json = accountJson(m_db, *m_db.account(*id));
      return r;
    }
    if (parts.size() < 3)
      return errorResponse(405, "method", "method not allowed");
    const qint64 id = parts[2].toLongLong();
    const auto acct = m_db.account(id);
    if (!acct)
      return errorResponse(404, "not_found", "no such account");

    if (parts.size() == 4 && parts[3] == "reconcile" && req.method == "POST")
      return reconcile(req, dev, *acct);
    if (parts.size() == 4 && parts[3] == "move" && req.method == "POST") {
      Response savedMove;
      const int direction = req.json.value("direction").toInt();
      if (direction != -1 && direction != 1)
        return errorResponse(400, "bad_request", "direction must be -1 or 1");
      const qint64 current = m_db.rowVersion("accounts", id);
      Response fail;
      if (!ifMatch(req, current, &fail, accountJson(m_db, *acct)))
        return fail;
      if (!m_db.moveAccount(id, direction))
        return errorResponse(400, "rejected", m_db.lastError().isEmpty() ? QStringLiteral("cannot move the account") : m_db.lastError());
      if (!recordChange("move", "accounts", id, dev.name, &savedMove))
        return savedMove;
      Response r;
      r.json = accountJson(m_db, *m_db.account(id));
      r.json.insert("revision", m_revision);
      return r;
    }

    if (parts.size() == 3 && req.method == "PUT") {
      const qint64 current = m_db.rowVersion("accounts", id);
      Response fail;
      if (!ifMatch(req, current, &fail, accountJson(m_db, *acct)))
        return fail;
      Account a = *acct;
      if (req.json.contains("name")) a.name = req.json.value("name").toString();
      if (req.json.contains("type")) a.type = accountTypeFromName(req.json.value("type").toString());
      if (req.json.contains("starting_balance_cents"))
        a.startingBalance = req.json.value("starting_balance_cents").toInteger();
      if (req.json.contains("opening_date"))
        a.openingDate = QDate::fromString(req.json.value("opening_date").toString(), Qt::ISODate);
      if (!m_db.updateAccount(a))
        return errorResponse(400, "rejected", m_db.lastError());
      if (!recordChange("update", "accounts", id, dev.name, &saved))
        return saved;
      return Response{200, accountJson(m_db, *m_db.account(id))};
    }
    if (parts.size() == 3 && req.method == "DELETE") {
      const qint64 current = m_db.rowVersion("accounts", id);
      Response fail;
      if (!ifMatch(req, current, &fail, accountJson(m_db, *acct)))
        return fail;
      if (!m_db.deleteAccount(id))
        return errorResponse(400, "rejected", m_db.lastError());
      if (!recordChange("delete", "accounts", id, dev.name, &saved))
        return saved;
      return Response{200, QJsonObject{{"deleted", true}}};
    }
    return errorResponse(405, "method", "method not allowed");
  }

  Response reconcile(const Request &req, const Device &dev, const Account &acct) {
    Response saved;
    if (!usesBankEntries(acct.type))
      return errorResponse(400, "rejected", "reconcile is available for bank and credit card accounts only");
    const QDate statementDate = QDate::fromString(req.json.value("statement_date").toString(), Qt::ISODate);
    if (!req.json.contains("statement_balance_cents"))
      return errorResponse(400, "bad_request", "statement_balance_cents is required");
    const Cents statement = req.json.value("statement_balance_cents").toInteger();
    const qint64 expectedRevision = req.json.value("revision").toInteger(-1);
    if (expectedRevision >= 0 && expectedRevision != m_revision) {
      Response r = errorResponse(409, "conflict", "the ledger changed since the reconcile was started");
      r.json.insert("revision", m_revision);
      return r;
    }
    QVector<qint64> ids;
    QSet<qint64> want;
    for (const auto &v : req.json.value("entry_ids").toArray()) {
      ids.append(v.toInteger());
      want.insert(v.toInteger());
    }
    const QVector<BankEntry> entries = m_db.bankEntries(acct.id);
    const auto last = m_db.lastReconcile(acct.id);
    const ReconcileStatus st = reconcileStatus(acct, entries, last, statementDate, statement);
    if (!st.canFinish)
      return errorResponse(400, "rejected", st.blockReason);
    QSet<qint64> cleared;
    for (const BankEntry &e : reconcileCandidates(acct, entries, statementDate))
      if (e.cleared)
        cleared.insert(e.id);
    if (cleared != want)
      return errorResponse(409, "conflict", "the cleared entries changed since the reconcile was started");
    if (st.difference != 0)
      return errorResponse(400, "rejected", "the difference must be $0.00 to finish");
    if (!m_db.finishReconcile(acct.id, statementDate, statement, ids))
      return errorResponse(409, "conflict", m_db.lastError());
    if (!recordChange("reconcile", "accounts", acct.id, dev.name, &saved))
        return saved;
    return Response{200, QJsonObject{{"ok", true}, {"revision", m_revision}}};
  }


  static QJsonObject holdingJson(Database &db, const Security &h) {
    return QJsonObject{{"id", h.id},
                       {"version", db.rowVersion("securities", h.id)},
                       {"ticker", h.ticker},
                       {"name", h.name},
                       {"manual_price", h.manualPrice},
                       {"manual_price_e4", h.manualPriceValue ? QJsonValue(*h.manualPriceValue) : QJsonValue()},
                       {"manual_price_as_of",
                        h.manualPriceAsOf.isValid() ? h.manualPriceAsOf.toString(Qt::ISODate) : QString()}};
  }

  // Holdings are created by brokerage entries; the server lets clients edit
  // them (ticker, name, manual price) with If-Match, like the desktop app.
  Response holdings(const Request &req, const Device &dev) {
    Response saved;
    const QStringList parts = req.path.split('/', Qt::SkipEmptyParts);
    if (parts.size() == 2 && req.method == "GET") {
      Response r;
      r.isArray = true;
      for (const Security &h : m_db.securities())
        r.array.append(holdingJson(m_db, h));
      return r;
    }
    if (parts.size() != 3)
      return errorResponse(404, "not_found", "holding id required");
    const qint64 id = parts[2].toLongLong();
    const auto h = m_db.security(id);
    if (!h)
      return errorResponse(404, "not_found", "no such holding");
    if (req.method == "GET")
      return Response{200, holdingJson(m_db, *h)};
    if (req.method != "PUT")
      return errorResponse(405, "method", "method not allowed");
    const qint64 current = m_db.rowVersion("securities", id);
    Response fail;
    if (!ifMatch(req, current, &fail, holdingJson(m_db, *h)))
      return fail;
    Security n = *h;
    if (req.json.contains("ticker"))
      n.ticker = req.json.value("ticker").toString().trimmed();
    if (req.json.contains("name"))
      n.name = req.json.value("name").toString().trimmed();
    if (req.json.contains("manual_price"))
      n.manualPrice = req.json.value("manual_price").toBool();
    if (req.json.contains("manual_price_e4")) {
      if (req.json.value("manual_price_e4").isNull())
        n.manualPriceValue.reset();
      else
        n.manualPriceValue = req.json.value("manual_price_e4").toInteger();
    }
    if (req.json.contains("manual_price_as_of"))
      n.manualPriceAsOf = QDate::fromString(req.json.value("manual_price_as_of").toString(), Qt::ISODate);
    m_db.setHistoryDevice(dev.name);
    if (!m_db.updateSecurity(n))
      return errorResponse(400, "rejected", m_db.lastError());
    if (!recordChange("update", "securities", id, dev.name, &saved))
      return saved;
    Response r;
    r.json = holdingJson(m_db, *m_db.security(id));
    r.json.insert("revision", m_revision);
    return r;
  }

  // Transfer links: each transfer id with the bank entries that share it.
  // Links are created and changed through the entries' transfer_id field.
  Response transfers() {
    QJsonArray arr;
    QSqlQuery q(m_db.db());
    if (!q.exec(QStringLiteral("SELECT t.id, t.created_at, t.version FROM transfers t ORDER BY t.id")))
      return errorResponse(500, "query", q.lastError().text());
    while (q.next()) {
      const qint64 id = q.value(0).toLongLong();
      QJsonArray linked;
      QSqlQuery e(m_db.db());
      e.prepare(QStringLiteral("SELECT id FROM bank_entries WHERE transfer_id = ? ORDER BY id"));
      e.addBindValue(id);
      if (e.exec())
        while (e.next())
          linked.append(e.value(0).toLongLong());
      arr.append(QJsonObject{{"id", id},
                             {"created_at", q.value(1).toLongLong()},
                             {"version", q.value(2).toLongLong()},
                             {"entry_ids", linked}});
    }
    Response r;
    r.isArray = true;
    r.array = arr;
    return r;
  }

  // Cached quotes as the server ledger holds them. Quote refresh stays on
  // the clients for now; refreshed prices reach the ledger through entries
  // and holdings.
  Response quotes() {
    QJsonArray arr;
    QSqlQuery q(m_db.db());
    if (!q.exec(QStringLiteral("SELECT symbol, price_e4, quote_time, fetched_at, source FROM quotes ORDER BY symbol")))
      return errorResponse(500, "query", q.lastError().text());
    while (q.next())
      arr.append(QJsonObject{{"symbol", q.value(0).toString()},
                             {"price_e4", q.value(1).toLongLong()},
                             {"quote_time", q.value(2).toLongLong()},
                             {"fetched_at", q.value(3).toLongLong()},
                             {"source", q.value(4).toString()}});
    Response r;
    r.isArray = true;
    r.array = arr;
    return r;
  }


  // Quotes are fetched by a client (which already has the quote provider and
  // its refresh schedule) and posted here, so every device sees the same
  // cached prices. The server does not contact quote providers itself.
  Response postQuote(const Request &req, const Device &dev) {
    Response saved;
    const QString symbol = req.json.value("symbol").toString().trimmed().toUpper();
    const qint64 price = req.json.value("price_e4").toInteger();
    if (symbol.isEmpty() || price <= 0)
      return errorResponse(400, "bad_request", "symbol and a positive price_e4 are required");
    const qint64 quoteTime = req.json.value("quote_time").toInteger(QDateTime::currentSecsSinceEpoch());
    const QString source = req.json.value("source").toString();
    QSqlQuery q(m_db.db());
    q.prepare(QStringLiteral("INSERT INTO quotes (symbol, price_e4, quote_time, fetched_at, source) VALUES (?, ?, ?, ?, ?) "
                             "ON CONFLICT(symbol) DO UPDATE SET price_e4 = excluded.price_e4, quote_time = excluded.quote_time, "
                             "fetched_at = excluded.fetched_at, source = excluded.source"));
    q.addBindValue(symbol);
    q.addBindValue(price);
    q.addBindValue(quoteTime);
    q.addBindValue(QDateTime::currentSecsSinceEpoch());
    q.addBindValue(source);
    if (!q.exec())
      return errorResponse(500, "query", q.lastError().text());
    {
      QSqlQuery clear(m_db.db());
      clear.prepare(QStringLiteral("DELETE FROM settings WHERE key = ?"));
      clear.addBindValue(QStringLiteral("quote_refresh_failure:") + symbol);
      (void)clear.exec();
    }
    if (!recordChange("quote", "quotes", 0, dev.name, &saved))
      return saved;
    return Response{200, QJsonObject{{"symbol", symbol}, {"price_e4", price}, {"revision", m_revision}}};
  }

  // Daily closes fetched by a client, posted here so every device shares the
  // same price history.
  Response postCloses(const Request &req, const Device &dev) {
    Response saved;
    const QString symbol = req.json.value("symbol").toString().trimmed().toUpper();
    if (symbol.isEmpty() || !req.json.value("closes").isArray())
      return errorResponse(400, "bad_request", "symbol and closes are required");
    QSqlDatabase db = m_db.db();
    if (!db.transaction())
      return errorResponse(500, "query", db.lastError().text());
    QSqlQuery q(db);
    q.prepare(QStringLiteral("INSERT INTO price_history (symbol, price_date, close_e4) VALUES (?, ?, ?) "
                             "ON CONFLICT(symbol, price_date) DO UPDATE SET close_e4 = excluded.close_e4"));
    for (const auto &v : req.json.value("closes").toArray()) {
      const QJsonObject c = v.toObject();
      const QDate date = QDate::fromString(c.value("date").toString(), Qt::ISODate);
      const qint64 close = c.value("close_e4").toInteger();
      if (!date.isValid() || close <= 0)
        continue; // never store a missing, zero or negative close
      q.bindValue(0, symbol);
      q.bindValue(1, date.toString(Qt::ISODate));
      q.bindValue(2, close);
      if (!q.exec()) {
        db.rollback();
        return errorResponse(500, "query", q.lastError().text());
      }
    }
    if (!db.commit())
      return errorResponse(500, "query", db.lastError().text());
    if (!recordChange("price_history", "price_history", 0, dev.name, &saved))
      return saved;
    return Response{200, QJsonObject{{"symbol", symbol}, {"revision", m_revision}}};
  }

  QJsonObject ledgerSettings() {
    QJsonObject o;
    QSqlQuery q(m_db.db());
    if (q.exec(QStringLiteral("SELECT key, value FROM settings ORDER BY key")))
      while (q.next())
        o.insert(q.value(0).toString(), q.value(1).toString());
    return o;
  }

  // Ledger settings (idle lock, backup folder). GET lists them, PUT /v1/settings/{key} sets one.
  Response settings(const Request &req, const Device &dev) {
    Response saved;
    const QStringList parts = req.path.split('/', Qt::SkipEmptyParts);
    if (parts.size() == 2 && req.method == "GET") {
      QJsonObject o;
      QSqlQuery q(m_db.db());
      if (q.exec(QStringLiteral("SELECT key, value FROM settings ORDER BY key")))
        while (q.next())
          o.insert(q.value(0).toString(), q.value(1).toString());
      return Response{200, o};
    }
    if (parts.size() != 3 || req.method != "PUT")
      return errorResponse(405, "method", "method not allowed");
    const QString key = QUrl::fromPercentEncoding(parts[2].toUtf8());
    if (!req.json.contains("value"))
      return errorResponse(400, "bad_request", "value is required");
    if (!m_db.setSetting(key, req.json.value("value").toString()))
      return errorResponse(400, "rejected", m_db.lastError());
    if (!recordChange("setting", "settings", 0, dev.name, &saved))
      return saved;
    return Response{200, QJsonObject{{"key", key}, {"value", req.json.value("value").toString()}}};
  }

  Response history(const Request &req) {
    const QStringList parts = req.path.split('/', Qt::SkipEmptyParts);
    if (parts.size() != 4)
      return errorResponse(404, "not_found", "no such endpoint");
    const EntryKind kind = parts[2] == "brokerage" ? EntryKind::Brokerage : EntryKind::Bank;
    QJsonArray arr;
    for (const EntryHistoryRecord &h : m_db.entryHistory(kind, parts[3].toLongLong()))
      arr.append(QJsonObject{{"id", h.id},
                             {"entry_id", h.entryId},
                             {"account_id", h.accountId},
                             {"account_name", h.accountName},
                             {"change", h.deleted ? "delete" : "edit"},
                             {"changed_at", h.changedAt.toString(Qt::ISODate)},
                             {"device", h.device},
                             {"snapshot", h.snapshot}});
    Response r;
    r.isArray = true;
    r.array = arr;
    return r;
  }
};

Server *g_server = nullptr;
int g_usr1Pipe[2] = {-1, -1};
void onSignal(int) {
  if (g_server)
    g_server->shutdown();
  std::_Exit(0);
}
void onBackupSignal(int) {
#ifndef Q_OS_WIN
  if (g_usr1Pipe[0] >= 0) {
    const char b = 1;
    const ssize_t ignored = ::write(g_usr1Pipe[0], &b, 1);
    (void)ignored;
  }
#endif
}

QString promptHidden(const QString &prompt) {
#ifndef Q_OS_WIN
  FILE *tty = fopen("/dev/tty", "r+");
  if (!tty)
    return {};
  termios oldt{};
  tcgetattr(fileno(tty), &oldt);
  termios newt = oldt;
  newt.c_lflag &= ~static_cast<tcflag_t>(ECHO);
  tcsetattr(fileno(tty), TCSAFLUSH, &newt);
  std::fputs(qPrintable(prompt), tty);
  std::fflush(tty);
  QByteArray buf;
  int c;
  while ((c = std::fgetc(tty)) != EOF && c != '\n')
    buf.append(static_cast<char>(c));
  tcsetattr(fileno(tty), TCSAFLUSH, &oldt);
  std::fputs("\n", tty);
  fclose(tty);
  QString s = QString::fromUtf8(buf);
  sodium_memzero(buf.data(), static_cast<size_t>(buf.size()));
  return s;
#else
  Q_UNUSED(prompt);
  return {};
#endif
}

bool writePrivateFile(const QString &path, const QByteArray &data) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
    return false;
  f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  return f.write(data) == data.size();
}

} // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName(QStringLiteral("zledgerd"));
  QCoreApplication::setApplicationVersion(QLatin1String(kVersionString));
  if (sodium_init() < 0) {
    err() << "zledgerd: cannot initialize libsodium\n";
    return 1;
  }

  QCommandLineParser parser;
  parser.setApplicationDescription(
      "zledgerd: shared zledger server.\n"
      "Commands:\n"
      "  run                 run the server (default)\n"
      "  init                create a new encrypted ledger on the server\n"
      "  import FILE         install a copy of an existing ledger as the server ledger\n"
      "  pair                create a one-time pairing code (valid 10 minutes)\n"
      "  devices             list paired devices\n"
      "  revoke ID           revoke a paired device\n");
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption({"state-dir", "Server state directory.", "dir", "/var/lib/zledger"});
  parser.addOption({"port", "Port on 127.0.0.1.", "port", "8789"});
  parser.addOption({"backup-dir", "Server backup directory.", "dir"});
  parser.addOption({"allowed-login", "Tailscale login allowed to connect.", "login"});
  parser.addOption({"require-app-capability",
                    "Optional: require this Tailscale app capability (see the server docs).", "capability"});
  parser.addOption({"password-stdin", "Read the password for init or import from standard input."});
  parser.addPositionalArgument("command", "Command.");
  parser.addPositionalArgument("args", "Command arguments.", "[args...]");
  parser.process(app);

  const QStringList pos = parser.positionalArguments();
  const QString cmd = pos.isEmpty() ? QStringLiteral("run") : pos.first();
  const QString stateDir = parser.value("state-dir");
  const QString ledger = QDir(stateDir).filePath("zledger.sqlite");
  QDir().mkpath(stateDir);

  auto readPassword = [&]() -> QString {
    if (parser.isSet("password-stdin")) {
      QTextStream in(stdin);
      return in.readLine();
    }
    return promptHidden("Ledger password: ");
  };

  if (cmd == "init") {
    if (QFileInfo::exists(ledger)) {
      err() << "zledgerd: a ledger already exists at " << ledger << "\n";
      return 1;
    }
    QString pw = readPassword();
    Database db;
    db.attachEncryptedPath(ledger);
    AuthManager auth(db);
    QString e;
    if (!auth.setUp(pw, &e)) {
      err() << "zledgerd: cannot create the ledger: " << (e.isEmpty() ? db.lastError() : e) << "\n";
      return 1;
    }
    db.close();
    pw.fill(QChar(0));
    out() << "Created " << ledger << "\n";
    out().flush();
    return 0;
  }

  if (cmd == "import") {
    if (pos.size() < 2) {
      err() << "usage: zledgerd import FILE\n";
      return 2;
    }
    if (QFileInfo::exists(ledger)) {
      err() << "zledgerd: a ledger already exists at " << ledger << "; not replacing it\n";
      return 1;
    }
    const QString src = pos[1];
    if (!QFileInfo(src).isFile() || !QFile::copy(src, ledger)) {
      err() << "zledgerd: cannot copy " << src << "\n";
      return 1;
    }
    QFile::setPermissions(ledger, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QString pw = readPassword();
    Database db;
    const bool ok = db.unlockEncrypted(ledger, pw);
    pw.fill(QChar(0));
    if (!ok) {
      err() << "zledgerd: the imported copy could not be opened: " << db.lastError() << "\n";
      db.close();
      QFile::remove(ledger);
      return 1;
    }
    const int schema = db.schemaVersion();
    db.close();
    out() << "Imported " << ledger << " (schema " << schema << ")\n";
    out().flush();
    return 0;
  }

  if (cmd == "pair") {
    const QString code = randomToken(9);
    const QJsonObject o{{"code_hash", sha256Hex(code)},
                        {"expires", QDateTime::currentSecsSinceEpoch() + kPairingLifetimeSecs}};
    if (!writePrivateFile(QDir(stateDir).filePath("pairing.json"), QJsonDocument(o).toJson())) {
      err() << "zledgerd: cannot write the pairing file\n";
      return 1;
    }
    out() << "Pairing code: " << code << " (valid 10 minutes, one use)\n";
    out().flush();
    return 0;
  }

  if (cmd == "devices" || cmd == "revoke") {
    const QString path = QDir(stateDir).filePath("devices.json");
    QFile f(path);
    QJsonArray a;
    if (f.open(QIODevice::ReadOnly))
      a = QJsonDocument::fromJson(f.readAll()).array();
    f.close();
    if (cmd == "devices") {
      for (const auto &v : a) {
        const QJsonObject o = v.toObject();
        out() << o.value("id").toString() << "  " << o.value("name").toString() << "  "
              << (o.value("revoked").toBool() ? "revoked" : "active") << "  " << o.value("created").toString() << "\n";
      }
      out().flush();
      return 0;
    }
    if (pos.size() < 2) {
      err() << "usage: zledgerd revoke ID\n";
      return 2;
    }
    bool found = false;
    for (qsizetype i = 0; i < a.size(); ++i) {
      QJsonObject o = a[i].toObject();
      if (o.value("id").toString() == pos[1]) {
        o.insert("revoked", true);
        a[i] = o;
        found = true;
      }
    }
    if (!found) {
      err() << "zledgerd: no device with id " << pos[1] << "\n";
      return 1;
    }
    writePrivateFile(path, QJsonDocument(a).toJson(QJsonDocument::Indented));
    out() << "Revoked " << pos[1] << "\n";
    out().flush();
    return 0;
  }

  if (cmd != "run") {
    err() << "zledgerd: unknown command " << cmd << "\n";
    return 2;
  }

  Server::Options o;
  o.stateDir = stateDir;
  o.ledgerPath = ledger;
  o.backupDir = parser.isSet("backup-dir") ? parser.value("backup-dir") : QDir(stateDir).filePath("backups");
  o.port = static_cast<quint16>(parser.value("port").toUShort());
  o.allowedLogin = parser.value("allowed-login");
  o.requiredCapability = parser.value("require-app-capability");
  if (o.allowedLogin.isEmpty()) {
    err() << "zledgerd: --allowed-login is required\n";
    return 2;
  }

  Server server(o);
  QString error;
  if (!server.init(&error)) {
    err() << "zledgerd: " << error << "\n";
    return 1;
  }
  if (!server.listen(QHostAddress::LocalHost, o.port)) {
    err() << "zledgerd: cannot listen on 127.0.0.1:" << o.port << ": " << server.errorString() << "\n";
    return 1;
  }
  err() << "zledgerd: listening on 127.0.0.1:" << o.port << "\n";
  g_server = &server;
  std::signal(SIGTERM, onSignal);
  std::signal(SIGINT, onSignal);
#ifndef Q_OS_WIN
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_usr1Pipe) == 0) {
    for (int fd : g_usr1Pipe) {
      ::fcntl(fd, F_SETFD, FD_CLOEXEC);
      ::fcntl(fd, F_SETFL, O_NONBLOCK);
    }
    auto *usr1Notifier = new QSocketNotifier(g_usr1Pipe[1], QSocketNotifier::Read, &server);
    QObject::connect(usr1Notifier, &QSocketNotifier::activated, &server, [&server] {
      char buf[64];
      while (::read(g_usr1Pipe[1], buf, sizeof buf) > 0) {}
      server.triggerBackup();
    });
    std::signal(SIGUSR1, onBackupSignal);
  }
#endif
  return app.exec();
}
