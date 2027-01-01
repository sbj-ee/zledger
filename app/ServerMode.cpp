#include "ServerMode.hpp"

#include "Model.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocale>
#include <QSettings>
#include <QStandardPaths>

#include <sodium.h>

namespace zledger {

ServerConfig ServerConfig::load() {
  QSettings s;
  ServerConfig c;
  c.url = s.value(QStringLiteral("server/url")).toString();
  c.device = s.value(QStringLiteral("server/device")).toString();
  c.paired = s.value(QStringLiteral("server/paired"), false).toBool();
  return c;
}

void ServerConfig::save() const {
  QSettings s;
  s.setValue(QStringLiteral("server/url"), url);
  s.setValue(QStringLiteral("server/device"), device);
  s.setValue(QStringLiteral("server/paired"), paired);
}

void ServerConfig::clear() {
  QSettings s;
  s.remove(QStringLiteral("server"));
  QFile::remove(tokenPath());
  QFile::remove(OfflineCache::defaultPath());
}

QString tokenPath() {
  return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/zledger-server-token");
}

namespace {
bool encryptToFile(const QByteArray &plain, const QString &password, const QString &path, QString *error) {
  QByteArray salt(crypto_pwhash_SALTBYTES, Qt::Uninitialized);
  randombytes_buf(salt.data(), static_cast<size_t>(salt.size()));
  QByteArray key;
  if (!Database::deriveKeyFor(password, salt, key)) {
    if (error) *error = QStringLiteral("Could not derive the key.");
    return false;
  }
  const QByteArray image = Database::encryptLedgerImage(plain, key, salt);
  sodium_memzero(key.data(), static_cast<size_t>(key.size()));
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile f(path);
  if (image.isEmpty() || !f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    if (error) *error = QStringLiteral("Could not write %1").arg(path);
    return false;
  }
  f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  const bool ok = f.write(image) == image.size();
  f.close();
  return ok;
}
} // namespace

bool saveToken(const QString &token, const QString &password, QString *error) {
  Database db;
  if (!db.open(QStringLiteral(":memory:")) || !db.setSetting(QStringLiteral("server_device_token"), token)) {
    if (error) *error = db.lastError();
    return false;
  }
  const QByteArray plain = db.serializePlain();
  db.close();
  return encryptToFile(plain, password, tokenPath(), error);
}

bool loadToken(const QString &password, QString *token, QString *error) {
  Database db;
  if (!db.openEncryptedReadOnly(tokenPath(), password)) {
    if (error) *error = db.lastError();
    return false;
  }
  const QString t = db.setting(QStringLiteral("server_device_token"));
  db.close();
  if (t.isEmpty()) {
    if (error) *error = QStringLiteral("No device token is stored.");
    return false;
  }
  if (token) *token = t;
  return true;
}

ServerSession::ServerSession(Database &db, ServerConfig config, QObject *parent)
    : QObject(parent), m_db(db), m_config(std::move(config)), m_client(QUrl(m_config.url)) {}

void ServerSession::setBanner(const QString &text) {
  if (m_banner == text)
    return;
  m_banner = text;
  emit bannerChanged(text);
}

bool ServerSession::loadSnapshot(QString *message) {
  ServerReply r = m_client.snapshot();
  if (!r.ok()) {
    if (message) *message = r.message();
    return false;
  }
  QString error;
  if (!m_db.isOpen() && !m_db.open(QStringLiteral(":memory:"))) {
    if (message) *message = m_db.lastError();
    return false;
  }
  if (!loadSnapshotInto(m_db, r.object, &error)) {
    if (message) *message = error;
    return false;
  }
  m_base = r.object;
  m_revision = r.object.value(QStringLiteral("revision")).toInteger();
  m_takenAt = r.object.value(QStringLiteral("taken_at")).toString();
  return true;
}

ServerSession::Start ServerSession::start(const QString &password, QString *message) {
  m_password = password;
  QString token;
  QString error;
  if (!loadToken(password, &token, &error)) {
    if (message) *message = QStringLiteral("Could not read the device token. Pair this device again.");
    return Start::Failed;
  }
  m_client.setToken(token);
  ServerReply st = m_client.status();
  if (st.reached() && st.ok()) {
    if (st.object.value(QStringLiteral("protocol")).toInt() != kClientProtocolVersion) {
      if (message) *message = QStringLiteral("Update zledger: the server speaks a different protocol.");
      return Start::Failed;
    }
    if (st.object.value(QStringLiteral("locked")).toBool()) {
      ServerReply u = m_client.unlock(password);
      if (!u.ok()) {
        if (message) *message = u.message();
        return Start::Failed;
      }
    }
    if (loadSnapshot(message)) {
      m_readOnly = false;
      saveCache();
      setBanner(QString());
      return Start::Online;
    }
    return Start::Failed;
  }
  if (st.reached()) {
    if (message) *message = st.message();
    return Start::Failed;
  }

  // Offline: read-only cached view.
  QString takenAt;
  m_db.close();
  if (!OfflineCache::open(m_db, OfflineCache::defaultPath(), password, &takenAt, &error)) {
    if (message)
      *message = QStringLiteral("The server is unreachable (%1), and there is no offline copy that opens with this password.")
                     .arg(st.error);
    return Start::Failed;
  }
  m_readOnly = true;
  const QDateTime t = QDateTime::fromString(takenAt, Qt::ISODate).toLocalTime();
  setBanner(QStringLiteral("Offline copy from %1. Read-only until the server is reachable.")
                .arg(t.isValid() ? QLocale().toString(t, QStringLiteral("MMM d, yyyy h:mm AP")) : takenAt));
  return Start::OfflineCache;
}

void ServerSession::saveCache() {
  if (m_readOnly || m_base.isEmpty())
    return;
  QString error;
  QDir().mkpath(QFileInfo(OfflineCache::defaultPath()).absolutePath());
  (void)OfflineCache::write(m_base, m_password, OfflineCache::defaultPath(), &error);
}

namespace {

QJsonObject findById(const QJsonArray &a, qint64 id) {
  for (const auto &v : a)
    if (v.toObject().value(QStringLiteral("id")).toInteger() == id)
      return v.toObject();
  return {};
}

bool differs(const QJsonObject &a, const QJsonObject &b, std::initializer_list<const char *> keys) {
  for (const char *k : keys)
    if (a.value(QLatin1String(k)) != b.value(QLatin1String(k)))
      return true;
  return false;
}

QJsonObject bankJson(const BankEntry &e) {
  return QJsonObject{{"id", e.id},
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

QJsonObject brokerageJson(const BrokerageEntry &e) {
  return QJsonObject{{"id", e.id},
                     {"account_id", e.accountId},
                     {"date", e.date.toString(Qt::ISODate)},
                     {"type", e.type},
                     {"description", e.description},
                     {"symbol", e.symbol},
                     {"shares_e6", e.shares},
                     {"price_e4", e.pricePerShare ? QJsonValue(*e.pricePerShare) : QJsonValue()},
                     {"cost_basis_cents", e.costBasis},
                     {"fees_cents", e.fees},
                     {"cash_amount_cents", e.cashAmount ? QJsonValue(*e.cashAmount) : QJsonValue()},
                     {"notes", e.notes}};
}

} // namespace

bool ServerSession::syncLocalChanges(QString *message) {
  if (m_readOnly || m_syncing || m_base.isEmpty())
    return true;
  m_syncing = true;
  bool changed = false;
  bool hadConflict = false;
  QString problem;

  auto send = [&](const QByteArray &method, const QString &path, const QJsonObject &body, const QByteArray &ifMatch) {
    ServerReply r = m_client.request(method, path, body, ifMatch);
    if (r.ok()) {
      changed = true;
      return true;
    }
    if (r.status == 409)
      hadConflict = true;
    problem = r.message();
    return false;
  };

  // Accounts: create, update, delete.
  QMap<qint64, qint64> newAccountIds;
  QSet<qint64> localAccounts;
  for (const Account &a : m_db.accounts()) {
    localAccounts.insert(a.id);
    const QJsonObject base = findById(m_base.value(QStringLiteral("accounts")).toArray(), a.id);
    QJsonObject body{{"name", a.name},
                     {"type", accountTypeName(a.type)},
                     {"starting_balance_cents", a.startingBalance},
                     {"opening_date", a.openingDate.isValid() ? a.openingDate.toString(Qt::ISODate) : QString()}};
    if (base.isEmpty()) {
      ServerReply r = m_client.request("POST", QStringLiteral("/v1/accounts"), body);
      if (r.ok()) {
        changed = true;
        newAccountIds.insert(a.id, r.object.value(QStringLiteral("id")).toInteger());
      } else {
        problem = r.message();
      }
    } else if (differs(base, body, {"name", "type", "starting_balance_cents", "opening_date"})) {
      send("PUT", QStringLiteral("/v1/accounts/%1").arg(a.id), body,
           QByteArray::number(base.value(QStringLiteral("version")).toInteger()));
    }
  }

  auto mapAccount = [&](qint64 id) { return newAccountIds.value(id, id); };

  // Entries per account, including accounts created locally.
  for (const Account &a : m_db.accounts()) {
    const bool bank = usesBankEntries(a.type);
    const QString kind = bank ? QStringLiteral("bank") : QStringLiteral("brokerage");
    const QString baseKey = bank ? QStringLiteral("bank_entries") : QStringLiteral("brokerage_entries");
    const QJsonArray baseRows = m_base.value(baseKey).toArray();
    QSet<qint64> seen;
    QVector<QPair<qint64, QJsonObject>> rows;
    if (bank) {
      for (const BankEntry &e : m_db.bankEntries(a.id))
        rows.append({e.id, bankJson(e)});
    } else {
      for (const BrokerageEntry &e : m_db.brokerageEntries(a.id))
        rows.append({e.id, brokerageJson(e)});
    }
    const bool localAccount = newAccountIds.contains(a.id);
    for (auto &row : rows) {
      seen.insert(row.first);
      row.second.insert(QStringLiteral("account_id"), mapAccount(a.id));
      const QJsonObject base = localAccount ? QJsonObject() : findById(baseRows, row.first);
      if (base.isEmpty()) {
        send("POST", QStringLiteral("/v1/entries/%1").arg(kind), row.second, {});
        continue;
      }
      bool diff = false;
      for (auto it = row.second.begin(); it != row.second.end(); ++it) {
        if (it.key() == QLatin1String("id"))
          continue;
        if (base.value(it.key()) != it.value())
          diff = true;
      }
      if (diff)
        send("PUT", QStringLiteral("/v1/entries/%1/%2").arg(kind).arg(row.first), row.second,
             QByteArray::number(base.value(QStringLiteral("version")).toInteger()));
    }
    if (!localAccount) {
      for (const auto &v : baseRows) {
        const QJsonObject b = v.toObject();
        if (b.value(QStringLiteral("account_id")).toInteger() == a.id && !seen.contains(b.value(QStringLiteral("id")).toInteger()))
          send("DELETE", QStringLiteral("/v1/entries/%1/%2").arg(kind).arg(b.value(QStringLiteral("id")).toInteger()), {},
               QByteArray::number(b.value(QStringLiteral("version")).toInteger()));
      }
    }
  }

  // Deleted accounts.
  for (const auto &v : m_base.value(QStringLiteral("accounts")).toArray()) {
    const QJsonObject b = v.toObject();
    if (!localAccounts.contains(b.value(QStringLiteral("id")).toInteger()))
      send("DELETE", QStringLiteral("/v1/accounts/%1").arg(b.value(QStringLiteral("id")).toInteger()), {},
           QByteArray::number(b.value(QStringLiteral("version")).toInteger()));
  }

  // Holdings.
  for (const Security &h : m_db.securities()) {
    const QJsonObject base = findById(m_base.value(QStringLiteral("holdings")).toArray(), h.id);
    if (base.isEmpty())
      continue;
    QJsonObject body{{"ticker", h.ticker},
                     {"name", h.name},
                     {"manual_price", h.manualPrice},
                     {"manual_price_e4", h.manualPriceValue ? QJsonValue(*h.manualPriceValue) : QJsonValue()},
                     {"manual_price_as_of", h.manualPriceAsOf.isValid() ? h.manualPriceAsOf.toString(Qt::ISODate) : QString()}};
    if (differs(base, body, {"ticker", "name", "manual_price", "manual_price_e4", "manual_price_as_of"}))
      send("PUT", QStringLiteral("/v1/holdings/%1").arg(h.id), body,
           QByteArray::number(base.value(QStringLiteral("version")).toInteger()));
  }

  // New reconcile records: finish them on the server.
  for (const Account &a : m_db.accounts()) {
    if (!usesBankEntries(a.type) || newAccountIds.contains(a.id))
      continue;
    const auto local = m_db.reconcileHistory(a.id);
    qsizetype baseCount = 0;
    for (const auto &v : m_base.value(QStringLiteral("reconcile_history")).toArray())
      if (v.toObject().value(QStringLiteral("account_id")).toInteger() == a.id)
        ++baseCount;
    if (local.size() <= baseCount || local.isEmpty())
      continue;
    const ReconcileRecord &rec = local.last();
    QJsonArray ids;
    for (const BankEntry &e : m_db.bankEntries(a.id))
      if (e.reconciled && e.cleared)
        ids.append(e.id);
    // Only entries reconciled by this finish: those reconciled now but not in the base.
    QJsonArray newly;
    for (const auto &v : ids) {
      const QJsonObject b = findById(m_base.value(QStringLiteral("bank_entries")).toArray(), v.toInteger());
      if (!b.value(QStringLiteral("reconciled")).toBool())
        newly.append(v);
    }
    const qint64 rev = m_client.status().object.value(QStringLiteral("revision")).toInteger();
    send("POST", QStringLiteral("/v1/accounts/%1/reconcile").arg(a.id),
         {{"statement_date", rec.statementDate.toString(Qt::ISODate)},
          {"statement_balance_cents", rec.endingBalance},
          {"entry_ids", newly},
          {"revision", rev}},
         {});
  }

  bool ok = true;
  if (changed || hadConflict || !problem.isEmpty()) {
    QString reload;
    if (!loadSnapshot(&reload)) {
      ok = false;
      if (message) *message = reload;
    }
    saveCache();
    emit ledgerChanged();
  }
  if (hadConflict)
    emit conflict(QStringLiteral("This change was not saved because the ledger was changed on another device. "
                                 "The current values were reloaded. %1").arg(problem));
  else if (!problem.isEmpty() && message)
    *message = problem;
  m_syncing = false;
  return ok && problem.isEmpty();
}

void ServerSession::pollChanges() {
  if (m_readOnly || m_syncing)
    return;
  ServerReply st = m_client.status();
  if (!st.reached()) {
    setBanner(QStringLiteral("Server unreachable. Changes cannot be saved until it is reachable again."));
    return;
  }
  if (!m_banner.isEmpty() && m_banner.startsWith(QStringLiteral("Server unreachable")))
    setBanner(QString());
  ServerReply ch = m_client.changes(m_revision, false);
  if (ch.ok() && ch.object.value(QStringLiteral("revision")).toInteger() != m_revision) {
    QString msg;
    if (loadSnapshot(&msg)) {
      saveCache();
      emit ledgerChanged();
    }
  }
}

} // namespace zledger
