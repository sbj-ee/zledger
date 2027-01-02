#include "ServerClient.hpp"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTimer>
#include <QVariant>

#include <sodium.h>

namespace zledger {

QString ServerReply::message() const {
  if (!error.isEmpty())
    return error;
  const QString m = object.value(QStringLiteral("message")).toString();
  return m.isEmpty() ? QStringLiteral("HTTP %1").arg(status) : m;
}

ServerClient::ServerClient(QUrl baseUrl) : m_base(std::move(baseUrl)) {}

void ServerClient::setExtraHeader(const QByteArray &name, const QByteArray &value) {
  m_extra.append({name, value});
}

ServerReply ServerClient::request(const QByteArray &method, const QString &path, const QJsonObject &body,
                                  const QByteArray &ifMatch) {
  ServerReply out;
  QUrl url = m_base;
  const qsizetype q = path.indexOf('?');
  url.setPath(url.path(QUrl::FullyEncoded) + (q < 0 ? path : path.left(q)), QUrl::TolerantMode);
  if (q >= 0)
    url.setQuery(path.mid(q + 1), QUrl::TolerantMode);
  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
  req.setRawHeader("X-Zledger-Protocol", QByteArray::number(kClientProtocolVersion));
  req.setRawHeader("Accept", "application/json");
  if (!m_token.isEmpty())
    req.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
  if (!ifMatch.isEmpty())
    req.setRawHeader("If-Match", ifMatch);
  for (const auto &h : m_extra)
    req.setRawHeader(h.first, h.second);
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

  QNetworkAccessManager nam;
  const QByteArray payload = (method == "GET" || method == "DELETE") && body.isEmpty()
                                 ? QByteArray()
                                 : QJsonDocument(body).toJson(QJsonDocument::Compact);
  QNetworkReply *reply = nam.sendCustomRequest(req, method, payload);
  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
  QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
  timer.start(m_timeoutMs);
  if (!reply->isFinished())
    loop.exec();
  if (!reply->isFinished()) {
    reply->abort();
    out.error = QStringLiteral("The server did not answer in time.");
    reply->deleteLater();
    return out;
  }
  const QVariant code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
  if (!code.isValid()) {
    out.error = reply->errorString();
    reply->deleteLater();
    return out;
  }
  out.status = code.toInt();
  const QByteArray data = reply->readAll();
  out.rawBody = data;
  const QJsonDocument doc = QJsonDocument::fromJson(data);
  out.object = doc.object();
  out.array = doc.array();
  reply->deleteLater();
  return out;
}

ServerReply ServerClient::status() { return request("GET", QStringLiteral("/v1/status")); }

ServerReply ServerClient::pair(const QString &code, const QString &device, const QString &password, const QString &totp) {
  QJsonObject body{{"code", code}, {"device", device}, {"password", password}};
  if (!totp.isEmpty())
    body.insert("totp", totp);
  ServerReply r = request("POST", QStringLiteral("/v1/pair"), body);
  if (r.ok())
    m_token = r.object.value(QStringLiteral("token")).toString();
  return r;
}

ServerReply ServerClient::unlock(const QString &password, const QString &totp) {
  QJsonObject body{{"password", password}};
  if (!totp.isEmpty())
    body.insert("totp", totp);
  return request("POST", QStringLiteral("/v1/unlock"), body);
}

ServerReply ServerClient::snapshot() { return request("GET", QStringLiteral("/v1/snapshot")); }

ServerReply ServerClient::downloadBackup() {
  const int saved = m_timeoutMs;
  m_timeoutMs = std::max(m_timeoutMs, 30000);
  ServerReply r = request("GET", QStringLiteral("/v1/backup"));
  m_timeoutMs = saved;
  return r;
}

ServerReply ServerClient::changes(qint64 since, bool wait) {
  const int saved = m_timeoutMs;
  if (wait)
    m_timeoutMs = std::max(m_timeoutMs, 35000);
  ServerReply r = request("GET", QStringLiteral("/v1/changes?since=%1%2").arg(since).arg(wait ? QString() : QStringLiteral("&wait=0")));
  m_timeoutMs = saved;
  return r;
}

namespace {

bool fail(QString *error, const QString &msg) {
  if (error)
    *error = msg;
  return false;
}

QVariant optInt(const QJsonObject &o, const char *key) {
  const QJsonValue v = o.value(QLatin1String(key));
  if (v.isNull() || v.isUndefined())
    return QVariant(QMetaType(QMetaType::LongLong));
  return v.toInteger();
}

// Row version from the server snapshot, so later commands send the right
// If-Match. A snapshot without versions (older server) falls back to 1.
qint64 ver(const QJsonObject &o) {
  const qint64 v = o.value(QStringLiteral("version")).toInteger(1);
  return v > 0 ? v : 1;
}

bool run(QSqlDatabase &db, const QString &sql, const QVariantList &binds, QString *error) {
  QSqlQuery q(db);
  q.prepare(sql);
  for (const QVariant &b : binds)
    q.addBindValue(b);
  if (!q.exec())
    return fail(error, q.lastError().text());
  return true;
}

} // namespace

bool loadSnapshotInto(Database &database, const QJsonObject &s, QString *error) {
  if (!database.isOpen())
    return fail(error, QStringLiteral("The cache database is not open."));
  QSqlDatabase db = database.db();
  if (!db.transaction())
    return fail(error, db.lastError().text());
  auto abort = [&](const QString &msg) {
    db.rollback();
    return fail(error, msg);
  };
  {
    QSqlQuery drop(db);
    (void)drop.exec(QStringLiteral("DROP TRIGGER IF EXISTS entry_history_no_delete"));
  }
  for (const char *table : {"bank_entries", "brokerage_entries", "reconcile_history", "transfers", "securities", "quotes",
                            "accounts", "entry_history", "price_history"}) {
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("DELETE FROM %1").arg(QLatin1String(table))))
      return abort(q.lastError().text());
  }
  for (const auto &v : s.value(QStringLiteral("transfers")).toArray()) {
    const QJsonObject t = v.toObject();
    if (!run(db, QStringLiteral("INSERT INTO transfers (id, created_at, version) VALUES (?, ?, ?)"),
             {t.value("id").toInteger(), t.value("created_at").toInteger(), ver(t)}, error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("accounts")).toArray()) {
    const QJsonObject a = v.toObject();
    const QString opening = a.value("opening_date").toString();
    if (!run(db,
             QStringLiteral("INSERT INTO accounts (id, name, type, starting_balance_cents, sort_order, opening_date, version) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?)"),
             {a.value("id").toInteger(), a.value("name").toString(), a.value("type").toString(),
              a.value("starting_balance_cents").toInteger(), a.value("sort_order").toInt(),
              opening.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(opening), ver(a)},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("holdings")).toArray()) {
    const QJsonObject h = v.toObject();
    const QString asOf = h.value("manual_price_as_of").toString();
    if (!run(db,
             QStringLiteral("INSERT INTO securities (id, ticker, name, price_mode, manual_price_e4, manual_price_as_of, version) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?)"),
             {h.value("id").toInteger(),
              h.value("ticker").toString().isEmpty() ? QVariant(QMetaType(QMetaType::QString))
                                                     : QVariant(h.value("ticker").toString()),
              h.value("name").toString(),
              h.value("manual_price").toBool() ? QStringLiteral("manual") : QStringLiteral("auto"), optInt(h, "manual_price_e4"),
              asOf.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(asOf), ver(h)},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("bank_entries")).toArray()) {
    const QJsonObject e = v.toObject();
    if (!run(db,
             QStringLiteral("INSERT INTO bank_entries (id, account_id, entry_date, type, number, description, amount_cents, "
                            "cleared, reconciled, notes, category, transfer_id, version) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
             {e.value("id").toInteger(), e.value("account_id").toInteger(), e.value("date").toString(),
              e.value("type").toString(), e.value("number").toString(), e.value("description").toString(),
              e.value("amount_cents").toInteger(), e.value("cleared").toBool() ? 1 : 0,
              e.value("reconciled").toBool() ? 1 : 0, e.value("notes").toString(), e.value("category").toString(),
              optInt(e, "transfer_id"), ver(e)},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("brokerage_entries")).toArray()) {
    const QJsonObject e = v.toObject();
    const qint64 sec = e.value("security_id").toInteger();
    if (!run(db,
             QStringLiteral("INSERT INTO brokerage_entries (id, account_id, entry_date, type, description, symbol, "
                            "security_id, shares_e6, price_e4, cost_basis_cents, fees_cents, cash_amount_cents, notes, version) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
             {e.value("id").toInteger(), e.value("account_id").toInteger(), e.value("date").toString(),
              e.value("type").toString(), e.value("description").toString(), e.value("symbol").toString(),
              sec > 0 ? QVariant(sec) : QVariant(QMetaType(QMetaType::LongLong)), e.value("shares_e6").toInteger(),
              optInt(e, "price_e4"), e.value("cost_basis_cents").toInteger(), e.value("fees_cents").toInteger(),
              optInt(e, "cash_amount_cents"), e.value("notes").toString(), ver(e)},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("reconcile_history")).toArray()) {
    const QJsonObject r = v.toObject();
    if (!run(db,
             QStringLiteral("INSERT INTO reconcile_history (id, account_id, statement_date, ending_balance_cents, finished_at) "
                            "VALUES (?, ?, ?, ?, ?)"),
             {r.value("id").toInteger(), r.value("account_id").toInteger(), r.value("statement_date").toString(),
              r.value("ending_balance_cents").toInteger(), r.value("finished_at").toInteger()},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("quotes")).toArray()) {
    const QJsonObject q = v.toObject();
    if (!run(db,
             QStringLiteral("INSERT INTO quotes (symbol, price_e4, quote_time, fetched_at, source) VALUES (?, ?, ?, ?, ?)"),
             {q.value("symbol").toString(), q.value("price_e4").toInteger(), q.value("quote_time").toInteger(),
              q.value("fetched_at").toInteger(), q.value("source").toString()},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("entry_history")).toArray()) {
    const QJsonObject h = v.toObject();
    if (!run(db,
             QStringLiteral("INSERT INTO entry_history (id, entry_id, account_id, account_name, entry_kind, change_type, changed_at, snapshot, device) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"),
             {h.value("id").toInteger(), h.value("entry_id").toInteger(), h.value("account_id").toInteger(),
              h.value("account_name").toString(), h.value("entry_kind").toString(), h.value("change_type").toString(),
              h.value("changed_at").toString(), h.value("snapshot").toString(),
              h.value("device").toString().isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(h.value("device").toString())},
             error))
      return abort(error ? *error : QString());
  }
  for (const auto &v : s.value(QStringLiteral("price_history")).toArray()) {
    const QJsonObject c = v.toObject();
    if (!run(db, QStringLiteral("INSERT OR REPLACE INTO price_history (symbol, price_date, close_e4) VALUES (?, ?, ?)"),
             {c.value("symbol").toString(), c.value("date").toString(), c.value("close_e4").toInteger()}, error))
      return abort(error ? *error : QString());
  }
  if (!run(db,
           QStringLiteral("CREATE TRIGGER IF NOT EXISTS entry_history_no_delete BEFORE DELETE ON entry_history "
                          "BEGIN SELECT RAISE(ABORT, 'entry history is append-only'); END"),
           {}, error))
    return abort(error ? *error : QString());
  // Ledger settings (quote refresh failures, idle lock, backup folder) come
  // from the server too. The client's own cache markers are kept.
  if (s.value(QStringLiteral("settings")).isObject()) {
    if (!run(db, QStringLiteral("DELETE FROM settings WHERE key NOT IN (?, ?)"),
             {QLatin1String(OfflineCache::kTakenAtSetting), QLatin1String(OfflineCache::kRevisionSetting)}, error))
      return abort(error ? *error : QString());
    const QJsonObject settings = s.value(QStringLiteral("settings")).toObject();
    for (auto it = settings.begin(); it != settings.end(); ++it) {
      if (it.key() == QLatin1String(OfflineCache::kTakenAtSetting) || it.key() == QLatin1String(OfflineCache::kRevisionSetting))
        continue;
      if (!run(db, QStringLiteral("INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value"),
               {it.key(), it.value().toString()}, error))
        return abort(error ? *error : QString());
    }
  }
  // Written directly: in server mode setSetting() would send a command.
  const QString upsert = QStringLiteral("INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value");
  if (!run(db, upsert, {QLatin1String(OfflineCache::kTakenAtSetting), s.value(QStringLiteral("taken_at")).toString()}, error) ||
      !run(db, upsert, {QLatin1String(OfflineCache::kRevisionSetting), QString::number(s.value(QStringLiteral("revision")).toInteger())}, error))
    return abort(error ? *error : QString());
  if (!db.commit())
    return abort(db.lastError().text());
  return true;
}

QString OfflineCache::defaultPath() {
  return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/zledger-cache.zlcache");
}

bool OfflineCache::write(const QJsonObject &snapshot, const QString &password, const QString &path, QString *error) {
  Database db;
  if (!db.open(QStringLiteral(":memory:")))
    return fail(error, db.lastError());
  if (!loadSnapshotInto(db, snapshot, error))
    return false;
  const QByteArray plain = db.serializePlain();
  db.close();
  if (plain.isEmpty())
    return fail(error, QStringLiteral("Could not serialize the offline copy."));
  QByteArray salt(crypto_pwhash_SALTBYTES, Qt::Uninitialized);
  randombytes_buf(salt.data(), static_cast<size_t>(salt.size()));
  QByteArray key;
  if (!Database::deriveKeyFor(password, salt, key))
    return fail(error, QStringLiteral("Could not derive the cache key."));
  const QByteArray image = Database::encryptLedgerImage(plain, key, salt);
  sodium_memzero(key.data(), static_cast<size_t>(key.size()));
  if (image.isEmpty())
    return fail(error, QStringLiteral("Could not encrypt the offline copy."));
  const QString tmp = path + QStringLiteral(".tmp");
  QFile f(tmp);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
    return fail(error, f.errorString());
  f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  const bool wrote = f.write(image) == image.size();
  f.close();
  if (!wrote) {
    QFile::remove(tmp);
    return fail(error, QStringLiteral("Could not write the offline copy."));
  }
  QFile::remove(path);
  if (!QFile::rename(tmp, path)) {
    QFile::remove(tmp);
    return fail(error, QStringLiteral("Could not replace the offline copy."));
  }
  return true;
}

bool OfflineCache::open(Database &db, const QString &path, const QString &password, QString *takenAt, QString *error) {
  if (!QFileInfo::exists(path))
    return fail(error, QStringLiteral("There is no offline copy."));
  if (!db.openEncryptedReadOnly(path, password))
    return fail(error, db.lastError());
  if (takenAt)
    *takenAt = db.setting(QLatin1String(kTakenAtSetting));
  return true;
}

} // namespace zledger
