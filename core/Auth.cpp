#include "Auth.hpp"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QMessageAuthenticationCode>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrl>
#include <QVariant>

#include <sodium.h>
#include <stdexcept>

namespace zledger {

// ---------------------------------------------------------------- passwords

QString PasswordHasher::hash(const QString &password) {
  if (sodium_init() < 0)
    return QString();
  const QByteArray pw = password.toUtf8();
  char out[crypto_pwhash_STRBYTES];
  if (crypto_pwhash_str_alg(out, pw.constData(), static_cast<unsigned long long>(pw.size()),
                            crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE,
                            crypto_pwhash_ALG_ARGON2ID13) != 0)
    return QString();
  QString result = QString::fromLatin1(out);
  sodium_memzero(out, sizeof out);
  return result;
}

bool PasswordHasher::verify(const QString &storedHash, const QString &password) {
  if (sodium_init() < 0 || storedHash.isEmpty())
    return false;
  const QByteArray stored = storedHash.toLatin1();
  if (stored.size() >= crypto_pwhash_STRBYTES)
    return false;
  const QByteArray pw = password.toUtf8();
  return crypto_pwhash_str_verify(stored.constData(), pw.constData(),
                                  static_cast<unsigned long long>(pw.size())) == 0;
}

bool PasswordHasher::needsRehash(const QString &storedHash) {
  const QByteArray stored = storedHash.toLatin1();
  if (stored.size() >= crypto_pwhash_STRBYTES)
    return true;
  return crypto_pwhash_str_needs_rehash(stored.constData(), crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                        crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0;
}

// ---------------------------------------------------------------- TOTP

QByteArray Totp::generateSecret(int bytes) {
  if (sodium_init() < 0)
    throw std::runtime_error("libsodium initialization failed");
  QByteArray s(bytes, Qt::Uninitialized);
  randombytes_buf(s.data(), static_cast<size_t>(bytes));
  return s;
}

QString Totp::base32Encode(const QByteArray &data) {
  static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
  QString out;
  int buffer = 0;
  int bits = 0;
  for (const char c : data) {
    buffer = (buffer << 8) | static_cast<unsigned char>(c);
    bits += 8;
    while (bits >= 5) {
      out.append(QLatin1Char(alphabet[(buffer >> (bits - 5)) & 31]));
      bits -= 5;
    }
  }
  if (bits > 0)
    out.append(QLatin1Char(alphabet[(buffer << (5 - bits)) & 31]));
  return out;
}

QByteArray Totp::base32Decode(const QString &text) {
  QByteArray out;
  int buffer = 0;
  int bits = 0;
  for (const QChar qc : text) {
    const char c = qc.toUpper().toLatin1();
    if (c == '=' || c == ' ')
      continue;
    int v = -1;
    if (c >= 'A' && c <= 'Z')
      v = c - 'A';
    else if (c >= '2' && c <= '7')
      v = c - '2' + 26;
    if (v < 0)
      return QByteArray();
    buffer = (buffer << 5) | v;
    bits += 5;
    if (bits >= 8) {
      out.append(static_cast<char>((buffer >> (bits - 8)) & 0xff));
      bits -= 8;
    }
  }
  return out;
}

quint32 Totp::code(const QByteArray &secret, qint64 unixSeconds, int digits) {
  const quint64 step = static_cast<quint64>(unixSeconds / kStepSeconds);
  QByteArray msg(8, 0);
  for (int i = 0; i < 8; ++i)
    msg[7 - i] = static_cast<char>((step >> (8 * i)) & 0xff);
  const QByteArray mac = QMessageAuthenticationCode::hash(msg, secret, QCryptographicHash::Sha1);
  const int offset = mac.at(mac.size() - 1) & 0x0f;
  const quint32 bin = ((static_cast<quint32>(static_cast<unsigned char>(mac.at(offset))) & 0x7f) << 24) |
                      (static_cast<quint32>(static_cast<unsigned char>(mac.at(offset + 1))) << 16) |
                      (static_cast<quint32>(static_cast<unsigned char>(mac.at(offset + 2))) << 8) |
                      static_cast<quint32>(static_cast<unsigned char>(mac.at(offset + 3)));
  quint32 mod = 1;
  for (int i = 0; i < digits; ++i)
    mod *= 10;
  return bin % mod;
}

QString Totp::formatCode(quint32 c, int digits) {
  return QString::number(c).rightJustified(digits, QLatin1Char('0'));
}

qint64 Totp::verify(const QByteArray &secret, const QString &codeText, qint64 unixSeconds,
                    qint64 lastUsedStep, int window) {
  QString digits = codeText;
  digits.remove(QLatin1Char(' '));
  if (digits.size() != kDigits)
    return -1;
  for (const QChar c : digits) {
    if (!c.isDigit())
      return -1;
  }
  const qint64 current = unixSeconds / kStepSeconds;
  for (int d = -window; d <= window; ++d) {
    const qint64 step = current + d;
    if (step < 0 || step <= lastUsedStep)
      continue;
    const QString expected = formatCode(code(secret, step * kStepSeconds));
    if (sodium_memcmp(expected.toLatin1().constData(), digits.toLatin1().constData(), kDigits) == 0)
      return step;
  }
  return -1;
}

QString Totp::otpauthUri(const QByteArray &secret, const QString &issuer, const QString &label) {
  return QStringLiteral("otpauth://totp/%1:%2?secret=%3&issuer=%1&algorithm=SHA1&digits=6&period=30")
      .arg(QString::fromLatin1(QUrl::toPercentEncoding(issuer)),
           QString::fromLatin1(QUrl::toPercentEncoding(label)), base32Encode(secret));
}

// ---------------------------------------------------------------- AuthManager

namespace {
struct UserRow {
  bool exists = false;
  QString hash;
  bool totpEnabled = false;
  QByteArray totpSecret;
  qint64 totpLastStep = 0;
};

UserRow loadUser(QSqlDatabase db) {
  UserRow u;
  QSqlQuery q(db);
  if (q.exec(QStringLiteral("SELECT password_hash, totp_enabled, totp_secret, totp_last_step FROM auth_user WHERE id = 1")) &&
      q.next()) {
    u.exists = true;
    u.hash = q.value(0).toString();
    u.totpEnabled = q.value(1).toInt() != 0;
    u.totpSecret = q.value(2).toByteArray();
    u.totpLastStep = q.value(3).toLongLong();
  }
  return u;
}
} // namespace

bool AuthManager::isSetUp() {
  if (m_db.hasEncryptedPath() && !m_db.isOpen())
    return QFileInfo::exists(m_db.encryptedPath());
  return loadUser(m_db.db()).exists;
}

bool AuthManager::setUp(const QString &password, QString *error) {
  if (isSetUp()) {
    if (error)
      *error = QStringLiteral("zledger is already set up");
    return false;
  }
  if (password.size() < PasswordHasher::kMinPasswordLength) {
    if (error)
      *error = QStringLiteral("Use at least %1 characters.").arg(PasswordHasher::kMinPasswordLength);
    return false;
  }
  const QString h = PasswordHasher::hash(password);
  if (h.isEmpty()) {
    if (error)
      *error = QStringLiteral("password hashing failed");
    return false;
  }
  const bool create = m_db.hasEncryptedPath();
  if (create && !m_db.createEncrypted(m_db.encryptedPath(), password)) {
    if (error)
      *error = m_db.lastError();
    return false;
  }
  bool ok = true;
  QString message;
  {
    QSqlQuery q(m_db.db());
    q.prepare(QStringLiteral("INSERT INTO auth_user (id, password_hash) VALUES (1, ?)"));
    q.addBindValue(h);
    if (!q.exec()) {
      ok = false;
      message = q.lastError().text();
    }
  }
  if (create) {
    if (ok && !m_db.finishCreation()) {
      ok = false;
      message = m_db.lastError();
    }
    // The setup dialog is followed by sign-in; keep nothing decrypted between them.
    m_db.close();
  }
  if (!ok && error)
    *error = message;
  return ok;
}

bool AuthManager::totpEnabled() { return loadUser(m_db.db()).totpEnabled; }

bool AuthManager::enableTotp(const QByteArray &secret, const QString &confirmCode, qint64 now, QString *error) {
  const qint64 step = Totp::verify(secret, confirmCode, now);
  if (step < 0) {
    if (error)
      *error = QStringLiteral("That code did not match. Check the time on your authenticator.");
    return false;
  }
  QSqlQuery q(m_db.db());
  q.prepare(QStringLiteral("UPDATE auth_user SET totp_enabled = 1, totp_secret = ?, totp_last_step = ? WHERE id = 1"));
  q.addBindValue(secret);
  q.addBindValue(step);
  const bool ok = q.exec() && q.numRowsAffected() == 1;
  return ok && (!m_db.isEncrypted() || m_db.save(false));
}

bool AuthManager::disableTotp(const QString &password, QString *error) {
  const UserRow u = loadUser(m_db.db());
  if (!u.exists || !PasswordHasher::verify(u.hash, password)) {
    if (error)
      *error = QStringLiteral("Wrong password.");
    return false;
  }
  QSqlQuery q(m_db.db());
  const bool ok = q.exec(QStringLiteral(
      "UPDATE auth_user SET totp_enabled = 0, totp_secret = NULL, totp_last_step = 0 WHERE id = 1"));
  return ok && (!m_db.isEncrypted() || m_db.save(false));
}

qint64 AuthManager::lockSecondsFor(int failures) {
  if (failures <= kFreeAttempts)
    return 0;
  qint64 secs = kBaseLockSeconds;
  for (int i = kFreeAttempts + 1; i < failures && secs < kMaxLockSeconds; ++i)
    secs *= 2;
  return std::min(secs, kMaxLockSeconds);
}

qint64 AuthManager::lockedUntil() {
  if (m_db.hasEncryptedPath())
    return m_db.externalLockout().lockedUntil;
  QSqlQuery q(m_db.db());
  if (q.exec(QStringLiteral("SELECT locked_until FROM auth_lockout WHERE id = 1")) && q.next())
    return q.value(0).toLongLong();
  return 0;
}

int AuthManager::failedAttempts() {
  if (m_db.hasEncryptedPath())
    return m_db.externalLockout().failedAttempts;
  QSqlQuery q(m_db.db());
  if (q.exec(QStringLiteral("SELECT failed_attempts FROM auth_lockout WHERE id = 1")) && q.next())
    return q.value(0).toInt();
  return 0;
}

void AuthManager::recordFailure(qint64 now) {
  const int failures = failedAttempts() + 1;
  const qint64 lock = lockSecondsFor(failures);
  if (m_db.hasEncryptedPath()) {
    m_db.close();
    m_db.setExternalLockout(Database::Lockout{failures, lock > 0 ? now + lock : 0, now});
    return;
  }
  QSqlQuery q(m_db.db());
  q.prepare(QStringLiteral(
      "UPDATE auth_lockout SET failed_attempts = ?, locked_until = ?, last_failure_at = ? WHERE id = 1"));
  q.addBindValue(failures);
  q.addBindValue(lock > 0 ? now + lock : 0);
  q.addBindValue(now);
  q.exec();
}

void AuthManager::resetFailures() {
  if (m_db.hasEncryptedPath()) {
    if (failedAttempts() != 0 || lockedUntil() != 0)
      m_db.setExternalLockout(Database::Lockout{});
    return;
  }
  QSqlQuery q(m_db.db());
  q.exec(QStringLiteral("UPDATE auth_lockout SET failed_attempts = 0, locked_until = 0 WHERE id = 1"));
}

SignInResult AuthManager::signIn(const QString &password, const QString &totpCode, qint64 now) {
  m_lastError.clear();
  if (now < lockedUntil())
    return SignInResult::LockedOut;
  if (m_db.hasEncryptedPath() && !m_db.isOpen()) {
    if (!isSetUp())
      return SignInResult::NotSetUp;
    // The password alone decrypts the ledger; two-factor codes never unlock
    // the encryption key.
    if (!m_db.unlockEncrypted(m_db.encryptedPath(), password)) {
      m_lastError = m_db.lastError();
      if (m_db.unlockRejected()) {
        recordFailure(now);
        return SignInResult::WrongPassword;
      }
      return SignInResult::Error;
    }
  }
  const UserRow u = loadUser(m_db.db());
  if (!u.exists)
    return SignInResult::NotSetUp;

  if (!PasswordHasher::verify(u.hash, password)) {
    recordFailure(now);
    return SignInResult::WrongPassword;
  }
  if (u.totpEnabled) {
    if (totpCode.trimmed().isEmpty())
      return SignInResult::TotpRequired; // not a failure: the UI asks for the code
    const qint64 step = Totp::verify(u.totpSecret, totpCode, now, u.totpLastStep);
    if (step < 0) {
      recordFailure(now);
      return SignInResult::WrongTotp;
    }
    QSqlQuery q(m_db.db());
    q.prepare(QStringLiteral("UPDATE auth_user SET totp_last_step = ? WHERE id = 1"));
    q.addBindValue(step);
    q.exec();
  }
  if (PasswordHasher::needsRehash(u.hash)) {
    QSqlQuery q(m_db.db());
    q.prepare(QStringLiteral("UPDATE auth_user SET password_hash = ? WHERE id = 1"));
    q.addBindValue(PasswordHasher::hash(password));
    q.exec();
  }
  resetFailures();
  if (m_db.isEncrypted() && !m_db.save(false)) {
    m_lastError = m_db.lastError();
    m_db.close();
    return SignInResult::Error;
  }
  return SignInResult::Ok;
}

bool AuthManager::changePassword(const QString &oldPassword, const QString &newPassword, qint64 now,
                                 QString *error) {
  const UserRow u = loadUser(m_db.db());
  if (!u.exists || now < lockedUntil() || !PasswordHasher::verify(u.hash, oldPassword)) {
    if (error)
      *error = QStringLiteral("Wrong password.");
    return false;
  }
  if (newPassword.size() < PasswordHasher::kMinPasswordLength) {
    if (error)
      *error = QStringLiteral("Use at least %1 characters.").arg(PasswordHasher::kMinPasswordLength);
    return false;
  }
  const QString newHash = PasswordHasher::hash(newPassword);
  auto writeHash = [&](const QString &hash) {
    QSqlQuery q(m_db.db());
    q.prepare(QStringLiteral("UPDATE auth_user SET password_hash = ? WHERE id = 1"));
    q.addBindValue(hash);
    return !hash.isEmpty() && q.exec();
  };
  if (!writeHash(newHash) || (m_db.isEncrypted() && !m_db.rekey(newPassword))) {
    writeHash(u.hash);
    if (error)
      *error = m_db.isEncrypted() && !m_db.lastError().isEmpty()
                   ? m_db.lastError()
                   : QStringLiteral("Could not change the password.");
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- Session

void Session::unlock(const QDateTime &now) {
  m_unlocked = true;
  m_lastActivity = now;
}

void Session::lock() { m_unlocked = false; }

void Session::noteActivity(const QDateTime &now) {
  if (m_unlocked)
    m_lastActivity = now;
}

bool Session::checkIdle(const QDateTime &now) {
  if (!m_unlocked)
    return false;
  if (m_idleMinutes > 0 && m_lastActivity.secsTo(now) >= qint64(m_idleMinutes) * 60)
    m_unlocked = false;
  return m_unlocked;
}

} // namespace zledger
