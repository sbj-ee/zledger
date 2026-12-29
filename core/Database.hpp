#pragma once

#include "Model.hpp"

#include <QSqlDatabase>
#include <QString>
#include <QVector>
#include <optional>

namespace zledger {

// Single local SQLite file through Qt SQL's QSQLITE driver. The schema is
// versioned with PRAGMA user_version; open() applies migrations in order.
class Database {
public:
  static constexpr int kSchemaVersion = 1;

  Database();
  ~Database();
  Database(const Database &) = delete;
  Database &operator=(const Database &) = delete;

  // path may be ":memory:". Creates and migrates the schema as needed.
  bool open(const QString &path);
  void close();
  bool isOpen() const;
  QString lastError() const { return m_error; }
  int schemaVersion();

  QSqlDatabase db() { return m_db; }

  // Default location: QStandardPaths::AppDataLocation + "/zledger.sqlite".
  static QString defaultPath();

  // Accounts
  QVector<Account> accounts();
  std::optional<Account> account(qint64 id);
  std::optional<qint64> addAccount(const Account &a);

  QVector<BankEntry> bankEntries(qint64 accountId);
  std::optional<qint64> addBankEntry(const BankEntry &e);
  QVector<BrokerageEntry> brokerageEntries(qint64 accountId);
  std::optional<qint64> addBrokerageEntry(const BrokerageEntry &e);

  // Settings (key/value)
  QString setting(const QString &key, const QString &fallback = QString());
  bool setSetting(const QString &key, const QString &value);

private:
  bool migrate();
  bool exec(const QString &sql);
  void setError(const QString &e) { m_error = e; }

  QString m_connection;
  QSqlDatabase m_db;
  QString m_error;
};

} // namespace zledger
