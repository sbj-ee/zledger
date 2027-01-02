#pragma once

#include "Database.hpp"

#include <QDateTime>
#include <QObject>
#include <QStringList>
#include <QString>

#include <functional>

namespace zledger {

// Encrypted backup and restore (0.4.0).
//
// A backup is a timestamped, encrypted copy of the ledger:
//
//   offset  size  field
//   0       8     magic "ZLBACK01"
//   8       4     backup format version (uint32 BE) = 1
//   12      4     ledger schema version (uint32 BE)
//   16      8     created-at, Unix seconds UTC (uint64 BE)
//   24      2     app version length in bytes (uint16 BE)
//   26      n     app version, UTF-8
//   26+n    8     Argon2id ops limit (uint64 BE)
//   34+n    8     Argon2id mem limit (uint64 BE)
//   42+n    16    Argon2id salt
//   58+n    24    secretstream header
//   82+n    ...   XChaCha20-Poly1305 secretstream of the SQLite image, one
//                 FINAL chunk; the whole header is authenticated as AD.
//
// The key is the ledger's current password-derived key and salt, so a backup
// opens with the password the ledger had when the backup was made.
class Backup {
public:
  static constexpr int kFormatVersion = 1;
  static constexpr const char *kSuffix = ".zledger-backup";

  struct Header {
    int formatVersion = 0;
    int schemaVersion = 0;
    QDateTime createdUtc;
    QString appVersion;
  };

  struct Summary {
    Header header;
    int accounts = 0;
    int entries = 0;
    Cents grandTotal = 0;
    bool incomplete = false; // a holding had no known price
    bool migrated = false;   // older schema, migrated in memory for the summary
  };

  enum class Reason { Ok, WrongPasswordOrDamaged, NewerSchema, NotEncryptedLedger, IoError };

  struct Opened {
    Reason reason = Reason::Ok;
    QString error;
    Header header;
    QByteArray plain; // decrypted SQLite image (memory only)
    QByteArray key;
    QByteArray salt;
    void wipe();
  };

  // "zledger-YYYYMMDD-HHMMSS.zledger-backup" in local time.
  static QString fileName(const QDateTime &localTime);
  static bool isBackupFileName(const QString &name);
  // Timestamp from the file name, local time; invalid if the name doesn't match.
  static QDateTime fileNameTime(const QString &name);
  // Collision suffix parsed from the name: 1 when there is none.
  static int fileNameSuffix(const QString &name);

  // True if bytes have a valid ZLBACK01 header prefix and minimum size.
  static bool isBackupImage(const QByteArray &bytes);
  // Builds the encrypted backup bytes from a consistent snapshot.
  static bool makeBackupBytes(Database &db, const QDateTime &createdUtc, const QString &appVersion, QByteArray &out,
                              QString *error = nullptr);
  // Writes already-encrypted backup bytes into folder (created if needed) atomically and prunes old backups.
  static bool writeBackupBytes(const QByteArray &bytes, const QString &folder, const QDateTime &nowLocal,
                               const QString &liveDbPath, QString *writtenPath = nullptr, QString *error = nullptr);
  // Writes a backup into folder (created if needed) atomically. Returns the path.
  static bool writeBackup(Database &db, const QString &folder, const QDateTime &nowLocal, const QString &appVersion,
                          QString *writtenPath = nullptr, QString *error = nullptr);

  // Reads and decrypts a backup fully in memory.
  static Opened openBackup(const QString &path, const QString &password);
  // Loads the image into a temporary in-memory database, checks the schema,
  // migrates older schemas, and computes the summary.
  static bool summarize(Opened &opened, Summary *summary, QString *error = nullptr, Reason *reason = nullptr);

  struct RestoreResult {
    bool ok = false;
    QString error;
    QString safetyCopyPath;
  };
  // Writes an encrypted safety copy of the current ledger next to the live DB,
  // then replaces the live ledger with the backup (migrated if older) and
  // reopens it with the backup's password. opened must have been summarized.
  static RestoreResult restore(Database &live, Opened &opened, const QString &password, const QDateTime &nowLocal);

  // Retention: newest backup for each of the last 30 days and for each of the
  // last 12 months (local calendar). Only regular files matching the exact
  // naming pattern are considered or removed; symlinks are never followed.
  static int prune(const QString &folder, const QDateTime &nowLocal, QStringList *removed = nullptr);

  enum class Platform { Linux, MacOS };
  static Platform currentPlatform();
  // Default backup folder. note explains a macOS fallback to local app data.
  static QString defaultFolder(const QString &home, Platform platform, QString *note = nullptr);
  // Configured folder (setting backup_folder) or the default.
  static QString configuredFolder(Database &db, const QString &home, Platform platform, QString *note = nullptr);

  // Empty if folder is acceptable; otherwise the reason it is refused.
  static QString folderProblem(const QString &folder, const QString &liveDbPath);
  // True if the live DB sits under ~/Box, ~/box or ~/Library/CloudStorage.
  static bool liveDbInSyncedFolder(const QString &liveDbPath, const QString &home);

  static constexpr const char *kFolderSetting = "backup_folder";
  static constexpr const char *kLastBackupSetting = "backup_last_utc";
  static constexpr const char *kFingerprintSetting = "backup_fingerprint";
  // Hash of the ledger content, ignoring the backup_* settings themselves.
  static QString contentFingerprint(Database &db);
  // True if the ledger changed since the last successful backup (or none yet).
  static bool changedSinceLastBackup(Database &db);
  static QDateTime lastBackupUtc(Database &db);
  static bool dailyBackupDue(Database &db, const QDateTime &nowUtc);
  // Newest valid backup timestamp found in folder (UTC), or invalid if none.
  static QDateTime latestBackupUtcInFolder(const QString &folder);
  // True if folder has no valid backup within the last 24 hours.
  static bool folderDailyBackupDue(const QString &folder, const QDateTime &nowUtc);

  static QString passwordWarning();
};

// Schedules automatic backups: once a day (checked on launch and hourly while
// running) and on close. The clock is injectable for tests.
class BackupScheduler : public QObject {
  Q_OBJECT
public:
  // Fetches an already-encrypted backup image from a remote source (server mode).
  using RemoteBackupProvider = std::function<bool(QByteArray &bytes, QString *error, bool automatic)>;

  BackupScheduler(Database &db, QObject *parent = nullptr);
  void setClockForTests(std::function<QDateTime()> clock) { m_clock = std::move(clock); }
  void setHomeForTests(const QString &home) { m_home = home; }
  void setRemoteBackupProvider(RemoteBackupProvider provider) { m_remoteBackup = std::move(provider); }
  bool canBackUp() const { return m_db.isOpen() && (m_db.isEncrypted() || static_cast<bool>(m_remoteBackup)); }

  QString folder(QString *note = nullptr) const;
  // Manual or automatic backup. Records the time in the settings table.
  bool backUpNow(QString *writtenPath = nullptr, QString *error = nullptr);
  // Backs up if the last backup is more than 24 hours old (or never made).
  bool runDailyIfDue();
  // Called before the ledger is saved and closed on quit or lock. Backs up
  // only if the ledger changed since the last successful backup.
  bool backupBeforeClose();
  void start();
  int backupsWritten() const { return m_written; }
  // Last automatic backup failure, kept across locking until a backup succeeds.
  QString automaticFailure() const { return m_automaticFailure; }

signals:
  void backupFinished(bool ok, const QString &message);

private:
  QDateTime now() const;
  Database &m_db;
  std::function<QDateTime()> m_clock;
  QString m_home;
  int m_written = 0;
  class QTimer *m_timer = nullptr;
  RemoteBackupProvider m_remoteBackup;
  bool m_automatic = false;
  QString m_automaticFailure;
  bool runAutomatic();
};

} // namespace zledger
