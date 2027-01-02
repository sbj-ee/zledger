#pragma once

// Client server mode (0.10.0): connection settings, the paired device token,
// and explicit server commands. Every user action is one API call carrying
// the row version; the view is refreshed only from the server's snapshot.
#include "Database.hpp"
#include "LedgerWriter.hpp"
#include "ServerClient.hpp"

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>

class QNetworkReply;
class QTimer;

namespace zledger {

struct ServerConfig {
  QString url;
  QString device;
  bool paired = false;
  bool configured() const { return paired && !url.isEmpty(); }
  static ServerConfig load();
  void save() const;
  static void clear();
};

// The device token is stored encrypted with the ledger password, never in a
// plain settings file.
QString tokenPath();
bool saveToken(const QString &token, const QString &password, QString *error = nullptr);
bool loadToken(const QString &password, QString *token, QString *error = nullptr);

class ServerSession : public QObject, public LedgerWriter {
  Q_OBJECT
public:
  void stopLongPoll();
  enum class Start { Online, OfflineCache, Failed };

  ServerSession(Database &db, ServerConfig config, QObject *parent = nullptr);
  ~ServerSession() override;

  // Connects, unlocks the server if needed, and loads a snapshot. If the
  // server cannot be reached, opens the encrypted offline cache read-only.
  Start start(const QString &password, QString *message);
  bool readOnly() const { return m_readOnly; }
  QString bannerText() const { return m_banner; }
  ServerClient &client() { return m_client; }
  // Applies a long-poll reload that was deferred while a dialog was open.
  void applyPendingReload();
  // Downloads an encrypted, consistent backup image from the server.
  bool downloadBackup(QByteArray &bytes, QString *error = nullptr, bool automatic = false);

  // LedgerWriter: explicit commands.
  std::optional<qint64> addAccount(const Account &a) override;
  bool updateAccount(const Account &a) override;
  bool deleteAccount(qint64 id) override;
  bool moveAccount(qint64 id, int direction) override;
  std::optional<qint64> addBankEntry(const BankEntry &e) override;
  bool updateBankEntry(const BankEntry &e) override;
  bool deleteBankEntry(qint64 id) override;
  bool setBankEntryCleared(qint64 id, bool cleared) override;
  bool setBankEntryFlags(qint64 id, bool cleared, bool reconciled) override;
  std::optional<qint64> addBrokerageEntry(const BrokerageEntry &e) override;
  bool updateBrokerageEntry(const BrokerageEntry &e) override;
  bool deleteBrokerageEntry(qint64 id) override;
  bool finishReconcile(qint64 accountId, QDate statementDate, Cents endingBalance,
                       const QVector<qint64> &entryIds) override;
  bool updateSecurity(const Security &s) override;
  bool setSetting(const QString &key, const QString &value) override;
  bool storeQuote(const QString &symbol, PriceE4 price, const QDateTime &quoteTime, const QString &source) override;
  bool storeCloses(const QString &symbol, const QVector<DailyClose> &rows) override;
  QString lastError() const override;

signals:
  void ledgerChanged();
  void bannerChanged(const QString &text);
  void readOnlyChanged(bool readOnly);
  void conflict(const QString &message);

private:
  bool loadSnapshot(QString *message);
  void setBanner(const QString &text);
  static QString offlineBanner(const QString &takenAt);
  void goOffline();
  void startReconnectTimer();
  void tryReconnect();
  void startLongPoll();
  bool refuseIfReadOnly();
  QByteArray versionOf(const QString &table, qint64 id);
  bool finish(const ServerReply &r, bool *conflictOut);

  Database &m_db;
  ServerConfig m_config;
  ServerClient m_client;
  QString m_password;
  qint64 m_revision = 0;
  bool m_readOnly = false;
  bool m_haveSnapshot = false;
  bool m_reloadPending = false;
  QString m_banner;
  QString m_takenAt;
  QString m_error;
  QNetworkAccessManager m_nam;
  QPointer<QNetworkReply> m_poll;
  QTimer *m_reconnectTimer = nullptr;
};

} // namespace zledger
