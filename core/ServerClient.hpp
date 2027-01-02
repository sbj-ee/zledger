#pragma once

// Client side of the shared zledger server (0.10.0). Headless: used by the
// app and by tests. Talks HTTPS/JSON to /v1 through tailscale serve.
#include "Database.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

namespace zledger {

constexpr int kClientProtocolVersion = 1;

struct ServerReply {
  int status = 0; // HTTP status, 0 when the server could not be reached
  QJsonObject object;
  QJsonArray array;
  QByteArray rawBody;
  QString error; // transport error, empty when a response arrived
  bool reached() const { return status != 0; }
  bool ok() const { return status >= 200 && status < 300; }
  QString message() const;
};

class ServerClient {
public:
  explicit ServerClient(QUrl baseUrl);

  void setToken(const QString &token) { m_token = token; }
  QString token() const { return m_token; }
  void setTimeoutMs(int ms) { m_timeoutMs = ms; }
  // Test hook: extra request headers, used to stand in for tailscale serve.
  void setExtraHeader(const QByteArray &name, const QByteArray &value);
  const QList<QPair<QByteArray, QByteArray>> &extraHeaders() const { return m_extra; }

  ServerReply status();
  ServerReply pair(const QString &code, const QString &device, const QString &password, const QString &totp = {});
  ServerReply unlock(const QString &password, const QString &totp = {});
  ServerReply snapshot();
  ServerReply downloadBackup();
  ServerReply changes(qint64 since, bool wait);
  ServerReply request(const QByteArray &method, const QString &path, const QJsonObject &body = {},
                      const QByteArray &ifMatch = {});

private:
  QUrl m_base;
  QString m_token;
  int m_timeoutMs = 15000;
  QList<QPair<QByteArray, QByteArray>> m_extra;
};

// Offline cache: the last snapshot, stored as an ordinary encrypted zledger
// ledger (same format and password), opened read-only.
class OfflineCache {
public:
  // Rebuilds a ledger image from a /v1/snapshot reply and writes it encrypted
  // with password to path (mode 0600). The snapshot time is kept in settings.
  static bool write(const QJsonObject &snapshot, const QString &password, const QString &path, QString *error = nullptr);
  // Opens the cache read-only into db (which must be closed). takenAt receives
  // the snapshot time (UTC ISO 8601).
  static bool open(Database &db, const QString &path, const QString &password, QString *takenAt,
                   QString *error = nullptr);
  static QString defaultPath();
  static constexpr const char *kTakenAtSetting = "server_cache_taken_at";
  static constexpr const char *kRevisionSetting = "server_cache_revision";
};

// Loads a /v1/snapshot reply into an open in-memory database, keeping ids.
bool loadSnapshotInto(Database &db, const QJsonObject &snapshot, QString *error = nullptr);

} // namespace zledger
