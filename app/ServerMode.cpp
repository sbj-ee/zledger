#include "ServerMode.hpp"

#include <QApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QLocale>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

#include "Backup.hpp"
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
    : QObject(parent), LedgerWriter(), m_db(db), m_config(std::move(config)), m_client(QUrl(m_config.url)) {
  m_client.setTimeoutMs(10000);
}

ServerSession::~ServerSession() {
  stopLongPoll();
  if (m_db.ledgerWriter() == this)
    m_db.setLedgerWriter(nullptr);
}

void ServerSession::setBanner(const QString &text) {
  if (m_banner == text)
    return;
  m_banner = text;
  emit bannerChanged(text);
}

QString ServerSession::offlineBanner(const QString &takenAt) {
  const QDateTime t = QDateTime::fromString(takenAt, Qt::ISODate).toLocalTime();
  return QStringLiteral("Offline copy from %1. Read-only until the server is reachable.")
      .arg(t.isValid() ? QLocale().toString(t, QStringLiteral("MMM d, yyyy h:mm AP")) : takenAt);
}

bool ServerSession::loadSnapshot(QString *message) {
  ServerReply r = m_client.snapshot();
  if (!r.ok()) {
    if (message) *message = r.message();
    if (!r.reached())
      goOffline();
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
  m_revision = r.object.value(QStringLiteral("revision")).toInteger();
  m_takenAt = r.object.value(QStringLiteral("taken_at")).toString();
  m_haveSnapshot = true;
  QDir().mkpath(QFileInfo(OfflineCache::defaultPath()).absolutePath());
  (void)OfflineCache::write(r.object, m_password, OfflineCache::defaultPath(), &error);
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
  m_db.setLedgerWriter(this);
  ServerReply st = m_client.status();
  if (st.reached() && st.ok()) {
    if (st.object.value(QStringLiteral("protocol")).toInt() != kClientProtocolVersion) {
      if (message) *message = QStringLiteral("Update zledger: the server speaks a different protocol.");
      return Start::Failed;
    }
    if (st.object.value(QStringLiteral("locked")).toBool()) {
      ServerReply u = m_client.unlock(password);
      if (!u.ok() && u.object.value(QStringLiteral("totp_required")).toBool()) {
        bool ok = false;
        const QString code = QInputDialog::getText(nullptr, QStringLiteral("zledger"),
                                                   QStringLiteral("Authenticator code:"), QLineEdit::Normal, QString(), &ok);
        if (!ok)
          return Start::Failed;
        u = m_client.unlock(password, code);
      }
      if (!u.ok()) {
        if (message) *message = u.message();
        return Start::Failed;
      }
    }
    if (!loadSnapshot(message))
      return Start::Failed;
    m_readOnly = false;
    setBanner(QString());
    startLongPoll();
    return Start::Online;
  }
  if (st.reached()) {
    if (message) *message = st.message();
    return Start::Failed;
  }

  QString takenAt;
  m_db.close();
  if (!OfflineCache::open(m_db, OfflineCache::defaultPath(), password, &takenAt, &error)) {
    if (message)
      *message = QStringLiteral("The server is unreachable (%1), and there is no offline copy that opens with this password.")
                     .arg(st.error);
    return Start::Failed;
  }
  m_readOnly = true;
  m_takenAt = takenAt;
  setBanner(offlineBanner(takenAt));
  startReconnectTimer();
  return Start::OfflineCache;
}

void ServerSession::goOffline() {
  if (m_readOnly)
    return;
  stopLongPoll();
  // Keep showing the last snapshot, read-only. It is also what the cache holds.
  m_readOnly = true;
  setBanner(offlineBanner(m_takenAt));
  emit readOnlyChanged(true);
  startReconnectTimer();
}

void ServerSession::startReconnectTimer() {
  if (!m_reconnectTimer) {
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setInterval(5000);
    connect(m_reconnectTimer, &QTimer::timeout, this, &ServerSession::tryReconnect);
  }
  m_reconnectTimer->start();
}

void ServerSession::tryReconnect() {
  if (!m_readOnly)
    return;
  ServerReply st = m_client.status();
  if (!st.reached() || !st.ok())
    return;
  if (st.object.value(QStringLiteral("locked")).toBool()) {
    ServerReply u = m_client.unlock(m_password);
    if (!u.ok())
      return;
  }
  // Load into a fresh in-memory database: the cache was opened read-only.
  m_db.close();
  QString message;
  if (!m_db.open(QStringLiteral(":memory:")) || !loadSnapshot(&message))
    return;
  m_reconnectTimer->stop();
  m_readOnly = false;
  setBanner(QString());
  emit readOnlyChanged(false);
  emit ledgerChanged();
  startLongPoll();
}

void ServerSession::startLongPoll() {
  if (m_poll || m_readOnly)
    return;
  QUrl url(m_config.url);
  url.setPath(url.path() + QStringLiteral("/v1/changes"));
  url.setQuery(QStringLiteral("since=%1").arg(m_revision));
  QNetworkRequest req(url);
  req.setRawHeader("X-Zledger-Protocol", QByteArray::number(kClientProtocolVersion));
  req.setRawHeader("Authorization", "Bearer " + m_client.token().toUtf8());
  for (const auto &h : m_client.extraHeaders())
    req.setRawHeader(h.first, h.second);
  m_poll = m_nam.get(req);
  QNetworkReply *reply = m_poll;
  connect(reply, &QNetworkReply::finished, this, [this, reply] {
    if (m_poll != reply) {
      reply->deleteLater();
      return;
    }
    m_poll = nullptr;
    const QVariant code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const QByteArray data = reply->readAll();
    reply->deleteLater();
    if (!code.isValid()) {
      goOffline();
      return;
    }
    const QJsonObject o = QJsonDocument::fromJson(data).object();
    if (code.toInt() == 200 && o.value(QStringLiteral("revision")).toInteger() != m_revision) {
      QWidget *modal = QApplication::activeModalWidget();
      if (modal && modal->isVisible()) {
        m_reloadPending = true;
      } else {
        QString msg;
        if (loadSnapshot(&msg))
          emit ledgerChanged();
        if (m_readOnly)
          return;
      }
    }
    QTimer::singleShot(code.toInt() == 200 ? 0 : 2000, this, [this] { startLongPoll(); });
  });
}

void ServerSession::stopLongPoll() {
  QNetworkReply *r = m_poll;
  if (!r)
    return;
  m_poll = nullptr;
  r->abort();
  r->deleteLater();
}

void ServerSession::applyPendingReload() {
  QWidget *modal = QApplication::activeModalWidget();
  if (!m_reloadPending || m_readOnly || (modal && modal->isVisible()))
    return;
  m_reloadPending = false;
  QString msg;
  if (loadSnapshot(&msg))
    emit ledgerChanged();
}

bool ServerSession::downloadBackup(QByteArray &bytes, QString *error, bool automatic) {
  bytes.clear();
  auto fail = [&](const QString &msg) {
    if (error)
      *error = msg;
    return false;
  };
  if (automatic && m_readOnly)
    return fail(QStringLiteral("The server is unreachable (offline mode)."));
  ServerReply r = m_client.downloadBackup();
  if (!r.reached()) {
    goOffline();
    return fail(QStringLiteral("Could not reach the zledger server to create a backup. Check your connection and try again. (%1)")
                    .arg(r.error));
  }
  if (r.status == 423)
    return fail(QStringLiteral("The server ledger is locked. Unlock it and try again."));
  if (r.status == 404)
    return fail(QStringLiteral("The server does not support downloading backups yet. Update zledger-server to 0.10.2 or newer."));
  if (!r.ok())
    return fail(r.message());
  if (!Backup::isBackupImage(r.rawBody))
    return fail(QStringLiteral("The server returned an invalid backup file."));
  bytes = r.rawBody;
  return true;
}

// ---- explicit commands ------------------------------------------------

QString ServerSession::lastError() const { return m_error; }

bool ServerSession::refuseIfReadOnly() {
  if (!m_readOnly)
    return false;
  m_error = QStringLiteral("The server is unreachable. This is a read-only offline copy, and edits are not queued.");
  return true;
}

QByteArray ServerSession::versionOf(const QString &table, qint64 id) {
  return QByteArray::number(m_db.loadedRowVersion(table, id));
}

bool ServerSession::finish(const ServerReply &r, bool *conflictOut) {
  if (r.ok()) {
    QString msg;
    const bool loaded = loadSnapshot(&msg);
    emit ledgerChanged();
    if (!loaded)
      m_error = msg;
    return loaded;
  }
  if (r.status == 409) {
    m_error = r.message();
    if (conflictOut)
      *conflictOut = true;
    QString detail = r.message();
    const QJsonObject current = r.object.value(QStringLiteral("current")).toObject();
    if (!current.isEmpty()) {
      QStringList lines;
      for (auto it = current.begin(); it != current.end(); ++it) {
        const QJsonValue v = it.value();
        lines << QStringLiteral("%1: %2").arg(it.key(), v.isDouble() ? QString::number(v.toDouble(), 'g', 15) : v.toVariant().toString());
      }
      detail += QStringLiteral("\n\nCurrent values on the server:\n") + lines.join('\n');
    }
    QString msg;
    (void)loadSnapshot(&msg);
    emit ledgerChanged();
    emit conflict(detail);
    return false;
  }
  m_error = r.message();
  if (!r.reached())
    goOffline();
  return false;
}

namespace {
QJsonObject accountBody(const Account &a) {
  return QJsonObject{{"name", a.name},
                     {"type", accountTypeName(a.type)},
                     {"starting_balance_cents", a.startingBalance},
                     {"opening_date", a.openingDate.isValid() ? a.openingDate.toString(Qt::ISODate) : QString()}};
}
QJsonObject bankBody(const BankEntry &e) {
  return QJsonObject{{"account_id", e.accountId},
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
QJsonObject brokerageBody(const BrokerageEntry &e) {
  return QJsonObject{{"account_id", e.accountId},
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

std::optional<qint64> ServerSession::addAccount(const Account &a) {
  if (refuseIfReadOnly())
    return std::nullopt;
  ServerReply r = m_client.request("POST", QStringLiteral("/v1/accounts"), accountBody(a));
  if (!finish(r, nullptr))
    return std::nullopt;
  return r.object.value(QStringLiteral("id")).toInteger();
}

bool ServerSession::updateAccount(const Account &a) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/accounts/%1").arg(a.id), accountBody(a), versionOf("accounts", a.id)), nullptr);
}

bool ServerSession::deleteAccount(qint64 id) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("DELETE", QStringLiteral("/v1/accounts/%1").arg(id), {}, versionOf("accounts", id)), nullptr);
}

bool ServerSession::moveAccount(qint64 id, int direction) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("POST", QStringLiteral("/v1/accounts/%1/move").arg(id), {{"direction", direction}},
                                 versionOf("accounts", id)),
                nullptr);
}

std::optional<qint64> ServerSession::addBankEntry(const BankEntry &e) {
  if (refuseIfReadOnly())
    return std::nullopt;
  ServerReply r = m_client.request("POST", QStringLiteral("/v1/entries/bank"), bankBody(e));
  if (!finish(r, nullptr))
    return std::nullopt;
  return r.object.value(QStringLiteral("id")).toInteger();
}

bool ServerSession::updateBankEntry(const BankEntry &e) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/entries/bank/%1").arg(e.id), bankBody(e), versionOf("bank_entries", e.id)), nullptr);
}

bool ServerSession::deleteBankEntry(qint64 id) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("DELETE", QStringLiteral("/v1/entries/bank/%1").arg(id), {}, versionOf("bank_entries", id)), nullptr);
}

bool ServerSession::setBankEntryCleared(qint64 id, bool cleared) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/entries/bank/%1").arg(id), {{"cleared", cleared}},
                                 versionOf("bank_entries", id)),
                nullptr);
}

bool ServerSession::setBankEntryFlags(qint64 id, bool cleared, bool reconciled) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/entries/bank/%1").arg(id),
                                 {{"cleared", cleared}, {"reconciled", reconciled}}, versionOf("bank_entries", id)),
                nullptr);
}

std::optional<qint64> ServerSession::addBrokerageEntry(const BrokerageEntry &e) {
  if (refuseIfReadOnly())
    return std::nullopt;
  ServerReply r = m_client.request("POST", QStringLiteral("/v1/entries/brokerage"), brokerageBody(e));
  if (!finish(r, nullptr))
    return std::nullopt;
  return r.object.value(QStringLiteral("id")).toInteger();
}

bool ServerSession::updateBrokerageEntry(const BrokerageEntry &e) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/entries/brokerage/%1").arg(e.id), brokerageBody(e),
                                 versionOf("brokerage_entries", e.id)),
                nullptr);
}

bool ServerSession::deleteBrokerageEntry(qint64 id) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("DELETE", QStringLiteral("/v1/entries/brokerage/%1").arg(id), {},
                                 versionOf("brokerage_entries", id)),
                nullptr);
}

bool ServerSession::finishReconcile(qint64 accountId, QDate statementDate, Cents endingBalance,
                                    const QVector<qint64> &entryIds) {
  if (refuseIfReadOnly())
    return false;
  QJsonArray ids;
  for (const qint64 id : entryIds)
    ids.append(id);
  // The server recomputes the cleared balance and refuses unless the
  // difference is exactly $0.00 and the cleared set is unchanged.
  return finish(m_client.request("POST", QStringLiteral("/v1/accounts/%1/reconcile").arg(accountId),
                                 {{"statement_date", statementDate.toString(Qt::ISODate)},
                                  {"statement_balance_cents", endingBalance},
                                  {"entry_ids", ids},
                                  {"revision", m_revision}}),
                nullptr);
}

bool ServerSession::updateSecurity(const Security &h) {
  if (refuseIfReadOnly())
    return false;
  QJsonObject body{{"ticker", h.ticker},
                   {"name", h.name},
                   {"manual_price", h.manualPrice},
                   {"manual_price_e4", h.manualPriceValue ? QJsonValue(*h.manualPriceValue) : QJsonValue()},
                   {"manual_price_as_of", h.manualPriceAsOf.isValid() ? h.manualPriceAsOf.toString(Qt::ISODate) : QString()}};
  return finish(m_client.request("PUT", QStringLiteral("/v1/holdings/%1").arg(h.id), body, versionOf("securities", h.id)), nullptr);
}

bool ServerSession::setSetting(const QString &key, const QString &value) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("PUT", QStringLiteral("/v1/settings/%1").arg(QString::fromLatin1(QUrl::toPercentEncoding(key))),
                                 {{"value", value}}),
                nullptr);
}

bool ServerSession::storeQuote(const QString &symbol, PriceE4 price, const QDateTime &quoteTime, const QString &source) {
  if (refuseIfReadOnly())
    return false;
  return finish(m_client.request("POST", QStringLiteral("/v1/quotes"),
                                 {{"symbol", symbol}, {"price_e4", price}, {"quote_time", quoteTime.toSecsSinceEpoch()},
                                  {"source", source}}),
                nullptr);
}

bool ServerSession::storeCloses(const QString &symbol, const QVector<DailyClose> &rows) {
  if (refuseIfReadOnly())
    return false;
  QJsonArray closes;
  for (const DailyClose &r : rows) {
    if (r.close <= 0 || !r.date.isValid())
      continue;
    closes.append(QJsonObject{{"date", r.date.toString(Qt::ISODate)}, {"close_e4", r.close}});
  }
  if (closes.isEmpty())
    return true;
  return finish(m_client.request("POST", QStringLiteral("/v1/price-history"),
                                 {{"symbol", symbol}, {"closes", closes}}),
                nullptr);
}

} // namespace zledger
