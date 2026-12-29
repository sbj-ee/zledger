#pragma once

#include "Database.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>

namespace zledger {

// Password hashing with libsodium argon2id (crypto_pwhash_str). The stored
// string carries the algorithm, parameters and salt.
class PasswordHasher {
public:
  static constexpr int kMinPasswordLength = 10;
  static QString hash(const QString &password);
  static bool verify(const QString &storedHash, const QString &password);
  static bool needsRehash(const QString &storedHash);
};

// RFC 6238 TOTP (HMAC-SHA1, 6 digits, 30-second step), optional and off by
// default. Verification accepts the neighboring steps (+/- 1) for clock skew.
class Totp {
public:
  static constexpr int kDigits = 6;
  static constexpr int kStepSeconds = 30;

  static QByteArray generateSecret(int bytes = 20);
  static QString base32Encode(const QByteArray &data);
  static QByteArray base32Decode(const QString &text);
  static quint32 code(const QByteArray &secret, qint64 unixSeconds, int digits = kDigits);
  static QString formatCode(quint32 code, int digits = kDigits);
  // Returns the matched time step, or -1. Steps <= lastUsedStep are rejected
  // (replay protection).
  static qint64 verify(const QByteArray &secret, const QString &code, qint64 unixSeconds,
                       qint64 lastUsedStep = 0, int window = 1);
  static QString otpauthUri(const QByteArray &secret, const QString &issuer, const QString &label);
};

enum class SignInResult {
  Ok,
  WrongPassword,
  TotpRequired,  // password ok, TOTP enabled: ask for the code
  WrongTotp,
  LockedOut,
  NotSetUp,
  Error
};

// Single-user authentication (decided by Stephen): exactly one user, created
// by the first-run setup wizard. Lockout state lives in SQLite so it survives
// restarts.
class AuthManager {
public:
  static constexpr int kFreeAttempts = 4;       // failures before any lockout
  static constexpr qint64 kBaseLockSeconds = 30; // 5th failure locks 30 s, then doubles
  static constexpr qint64 kMaxLockSeconds = 3600;

  explicit AuthManager(Database &db) : m_db(db) {}

  bool isSetUp();
  // Creates the single user. Fails if a user already exists or the password
  // is shorter than kMinPasswordLength.
  bool setUp(const QString &password, QString *error = nullptr);

  bool totpEnabled();
  // Turns TOTP on after the user confirms a code from the new secret.
  bool enableTotp(const QByteArray &secret, const QString &confirmCode, qint64 now, QString *error = nullptr);
  bool disableTotp(const QString &password, QString *error = nullptr);

  SignInResult signIn(const QString &password, const QString &totpCode, qint64 now);
  bool changePassword(const QString &oldPassword, const QString &newPassword, qint64 now, QString *error = nullptr);

  QString lastError() const { return m_lastError; }
  qint64 lockedUntil();
  int failedAttempts();
  // Lock duration after n consecutive failures (0 while n <= kFreeAttempts).
  static qint64 lockSecondsFor(int failures);

private:
  void recordFailure(qint64 now);
  void resetFailures();
  Database &m_db;
  QString m_lastError;
};

// In-memory session. Nothing is persisted: every launch starts locked.
class Session {
public:
  explicit Session(int idleTimeoutMinutes = 15) : m_idleMinutes(idleTimeoutMinutes) {}

  void unlock(const QDateTime &now);
  void lock();
  void noteActivity(const QDateTime &now);
  // Locks if idle for at least the timeout. Returns true if the session is
  // unlocked afterwards.
  bool checkIdle(const QDateTime &now);

  // The idle-lock choices offered by Settings. There is no way to disable it.
  static constexpr int kDefaultIdleMinutes = 15;
  static QList<int> idleTimeoutChoices() { return {5, 15, 30, 60}; }
  static bool isValidIdleTimeout(int minutes) { return idleTimeoutChoices().contains(minutes); }
  static int parseIdleTimeout(const QString &value) {
    for (const int minutes : idleTimeoutChoices()) {
      if (value == QString::number(minutes))
        return minutes;
    }
    return kDefaultIdleMinutes;
  }
  static int loadIdleTimeout(Database &db) {
    if (!db.isOpen())
      return kDefaultIdleMinutes;
    return parseIdleTimeout(db.setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("15")));
  }

  bool isUnlocked() const { return m_unlocked; }
  int idleTimeoutMinutes() const { return m_idleMinutes; }
  void setIdleTimeoutMinutes(int m) { m_idleMinutes = m; }
  QDateTime lastActivity() const { return m_lastActivity; }

private:
  bool m_unlocked = false;
  int m_idleMinutes;
  QDateTime m_lastActivity;
};

} // namespace zledger
