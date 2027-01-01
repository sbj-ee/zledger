#pragma once

#include "Model.hpp"
#include "LedgerWriter.hpp"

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
  static constexpr int kSchemaVersion = 7;

  Database();
  ~Database();
  Database(const Database &) = delete;
  Database &operator=(const Database &) = delete;

  // Opens an in-memory database. Disk paths are refused so that a plaintext
  // ledger is never written to disk.
  bool open(const QString &path);
  bool createEncrypted(const QString &path, const QString &password);
  bool unlockEncrypted(const QString &path, const QString &password);
  // Read-only open for comparison tools (zledger-diff). Decrypts the file
  // into memory and migrates an older schema in memory only. Unlike
  // unlockEncrypted(), it takes no lock file, never writes a pre-upgrade
  // backup, never rewrites the file, and does not start autosave. The file is
  // only read. close() does not save it.
  bool openEncryptedReadOnly(const QString &path, const QString &password, int *schemaOnDisk = nullptr);
  // Reads the plaintext Argon2id salt from an encrypted ledger's header
  // without decrypting it. Returns an empty array if the file is not a
  // zledger ledger file.
  static QByteArray encryptedLedgerSalt(const QString &path);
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

  // Server mode: route mutations through explicit server commands.
  void setLedgerWriter(LedgerWriter *writer) { m_writer = writer; }
  LedgerWriter *ledgerWriter() const { return m_writer; }
  // Version of a row as loaded from the server snapshot (0 if missing).
  qint64 loadedRowVersion(const QString &table, qint64 id) { return rowVersion(table, id); }

  // Schema 7: optimistic concurrency. Row versions of mutable tables.
  // Returns 0 when the row does not exist, -1 on error.
  qint64 rowVersion(const QString &table, qint64 id);
  // Device name recorded in entry history rows written from now on (server
  // use). Empty means NULL.
  void setHistoryDevice(const QString &device) { m_historyDevice = device; }
  QString historyDevice() const { return m_historyDevice; }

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

  // Updates name, type and starting balance. sort_order is unchanged.
  // Changing the type is refused while the account has entries (this also
  // covers changing to or from Credit Card).
  bool updateAccount(const Account &a);
  // Deletes an account only when it has no entries. Returns false and sets
  // lastError() when entries remain or the account does not exist.
  bool deleteAccount(qint64 id);
  // Number of bank or brokerage entries in the account.
  int entryCount(qint64 accountId);

  QVector<BankEntry> bankEntries(qint64 accountId);
  std::optional<qint64> addBankEntry(const BankEntry &e);
  bool updateBankEntry(const BankEntry &e);
  bool deleteBankEntry(qint64 id);
  // Sets the cleared and reconciled flags independently.
  bool setBankEntryFlags(qint64 id, bool cleared, bool reconciled);
  // Sets only the cleared flag (reconcile ticks).
  bool setBankEntryCleared(qint64 id, bool cleared);

  // Reconcile history (schema 3), oldest first.
  QVector<ReconcileRecord> reconcileHistory(qint64 accountId);
  // The most recent finished reconcile: latest statement date, then latest id.
  std::optional<ReconcileRecord> lastReconcile(qint64 accountId);
  // Marks the given cleared entries of the account reconciled and records the
  // history row, in one transaction. The caller checks the difference first.
  bool finishReconcile(qint64 accountId, QDate statementDate, Cents endingBalance,
                       const QVector<qint64> &entryIds, QDateTime finishedAt = QDateTime());
  QVector<BrokerageEntry> brokerageEntries(qint64 accountId);
  std::optional<qint64> addBrokerageEntry(const BrokerageEntry &e);
  bool updateBrokerageEntry(const BrokerageEntry &e);
  bool deleteBrokerageEntry(qint64 id);

  // Holdings (schema 4), ordered by label.
  QVector<Security> securities();
  std::optional<Security> security(qint64 id);
  std::optional<Security> securityByTicker(const QString &ticker);
  // Updates ticker, name, price mode, manual price and its as-of date.
  // A holding without a ticker is always manual. Refuses a ticker already
  // used by another holding.
  bool updateSecurity(const Security &s);

  // Entry edit history (schema 5), append-only.
  std::optional<BankEntry> bankEntry(qint64 id);
  std::optional<BrokerageEntry> brokerageEntry(qint64 id);
  // Every history row for an entry id, oldest first (may span reused ids).
  QVector<EntryHistoryRecord> entryHistory(EntryKind kind, qint64 entryId);
  // History of the entry that exists now: rows after the last delete of its id.
  QVector<EntryHistoryRecord> liveEntryHistory(EntryKind kind, qint64 entryId);
  // History of a deleted entry, ending with its delete row.
  QVector<EntryHistoryRecord> entryHistoryForLife(const EntryHistoryRecord &deleted);
  // Delete rows of an account, newest first.
  QVector<EntryHistoryRecord> deletedEntries(qint64 accountId);

  // Settings (key/value)
  QString setting(const QString &key, const QString &fallback = QString());
  bool setSetting(const QString &key, const QString &value);

private:
  bool migrate();
  bool recordEntryHistory(EntryKind kind, qint64 entryId, qint64 accountId, const QString &changeType,
                          const QJsonObject &snapshot);
  std::optional<qint64> resolveSecurity(const BrokerageEntry &e);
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
  QString m_historyDevice;
  LedgerWriter *m_writer = nullptr;

public:
  // First save of a newly created ledger happens once the user exists.
  bool finishCreation();

  // Backup support (0.4.0). All plaintext stays in memory.
  bool snapshotPlain(QByteArray &out);
  bool currentKeyMaterial(QByteArray &key, QByteArray &salt) const;
  // Loads a plaintext SQLite image into an open :memory: database.
  bool adoptPlainImage(const QByteArray &plain);
  // Migrates an older schema; rejects a newer one with a clear message.
  bool migrateIfOlder();
  QByteArray serializePlain();
  static bool deriveKeyFor(const QString &password, const QByteArray &salt, QByteArray &key);
  static QByteArray encryptLedgerImage(const QByteArray &plain, const QByteArray &key, const QByteArray &salt);
  // Atomically replaces the live encrypted file, then reopens it with password
  // without first saving the old in-memory ledger.
  bool replaceLiveWith(const QByteArray &ledgerFile, const QString &password);
};

} // namespace zledger
