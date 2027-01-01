#pragma once

// Client server mode (0.10.0): connection settings, the paired device token,
// and syncing the in-memory view of the server ledger.
#include "Database.hpp"
#include "ServerClient.hpp"

#include <QJsonObject>
#include <QObject>
#include <QString>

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

class ServerSession : public QObject {
  Q_OBJECT
public:
  enum class Start { Online, OfflineCache, Failed };

  ServerSession(Database &db, ServerConfig config, QObject *parent = nullptr);

  // Connects, unlocks the server if needed, and loads a snapshot. If the
  // server cannot be reached, opens the encrypted offline cache read-only.
  Start start(const QString &password, QString *message);
  bool readOnly() const { return m_readOnly; }
  QString bannerText() const { return m_banner; }
  ServerClient &client() { return m_client; }

  // Pushes local edits to the server, then reloads the snapshot.
  bool syncLocalChanges(QString *message);
  // Reloads from the server when another device changed the ledger.
  void pollChanges();
  // Writes the offline cache from the latest snapshot.
  void saveCache();

signals:
  void ledgerChanged();
  void bannerChanged(const QString &text);
  void conflict(const QString &message);

private:
  bool loadSnapshot(QString *message);
  void setBanner(const QString &text);

  Database &m_db;
  ServerConfig m_config;
  ServerClient m_client;
  QString m_password;
  QJsonObject m_base;
  qint64 m_revision = 0;
  bool m_readOnly = false;
  bool m_syncing = false;
  QString m_banner;
  QString m_takenAt;
};

} // namespace zledger
