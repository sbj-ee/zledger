#pragma once

#include "Model.hpp"

#include <QByteArray>
#include <QLockFile>
#include <QSqlDatabase>
#include <QTimer>
#include <QString>
#include <QVector>
#include <array>
#include <memory>
#include <optional>

namespace zledger {

// SQLite through Qt SQL's QSQLITE driver. The schema is versioned with
// PRAGMA user_version. The application uses only encrypted databases:
// createEncrypted() / unlockEncrypted() keep SQLite in memory and store only
// authenticated ciphertext on disk. open(":memory:") is for transient use.
class Database {
public:
  static constexpr int kSchemaVersion = 1;

  Database();
  ~Database();
  Database(const Database &) = delete;
  Database &operator=(const Database &) = delete;

  // Opens an in-memory database. Disk paths are refused so that a plaintext
  // ledger is never written to disk.
  bool open(const QString &path);
  bool createEncrypted(const QString &path, const QString &password);
  bool unlockEncrypted(const QString &path, const QString &password);
  // Derives a new encryption key with a new salt and atomically replaces the
  // file. The caller updates the password hash inside the database.
  bool rekey(const QString &newPassword);

  bool isEncrypted() const { return m_encrypted; }
  // Writes the whole database atomically as ciphertext. With force=false,
  // does nothing when nothing changed since the last save.
  bool save(bool force = true);

  // Saves pending changes (if encrypted), closes SQLite and wipes the key.
  void close();
  bool isOpen() const;
  QString lastError() const { return m_error; }
  int schemaVersion();

  QSqlDatabase db() { return m_db; }

  // Lockout state must be readable before decryption; encrypted ledgers keep
  // these counters in a small sidecar file containing no ledger data.
  struct Lockout {
    int failedAttempts = 0;
    qint64 lockedUntil = 0;
    qint64 lastFailureAt = 0;
  };
  bool hasEncryptedPath() const { return !m_encryptedPath.isEmpty(); }
  void attachEncryptedPath(const QString &path);
  QString encryptedPath() const { return m_encryptedPath; }
  bool unlockRejected() const { return m_unlockRejected; }
  Lockout externalLockout() const;
  bool setExternalLockout(const Lockout &l);

  // Default location: QStandardPaths::AppDataLocation + "/zledger.sqlite".
  static QString defaultPath();

  // Accounts
  QVector<Account> accounts();
  std::optional<Account> account(qint64 id);
  std::optional<qint64> addAccount(const Account &a);
  // Moves an account one place up (-1) or down (+1). Returns false at either
  // end or if the account does not exist.
  bool moveAccount(qint64 id, int direction);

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
  bool openConnection();
  void closeConnection();
  void startAutosave();
  void wipeKey();
  void wipeSqliteMemory();
  bool lockFile(const QString &path);
  int changeCount();
  void setError(const QString &e) { m_error = e; }
  void persistChange();

  QString m_connection;
  QSqlDatabase m_db;
  QString m_error;
  QString m_encryptedPath;
  bool m_encrypted = false;
  bool m_deferCreate = false;
  bool m_unlockRejected = false;
  std::array<unsigned char, 32> m_key{};
  std::array<unsigned char, 16> m_salt{};
  int m_savedChanges = 0;
  std::unique_ptr<class QTimer> m_autosave;
  std::unique_ptr<QLockFile> m_lockFile;

public:
  // First save of a newly created ledger happens once the user exists.
  bool finishCreation();
};

} // namespace zledger
