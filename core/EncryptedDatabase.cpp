#include "Database.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QTemporaryFile>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QTimer>
#include <QVariant>
#include <QtEndian>
#include <dlfcn.h>
#include <sodium.h>

#include <cstring>

// The serialization functions must come from the same SQLite library that the
// Qt driver uses. Resolve them from the loaded driver plugin; on macOS and
// Linux that plugin may link to the system SQLite or to its own copy.
struct sqlite3;
struct sqlite3_backup;

namespace zledger {
namespace {

struct SqliteApi {
  unsigned char *(*serialize)(sqlite3 *, const char *, long long *, unsigned) = nullptr;
  int (*deserialize)(sqlite3 *, const char *, unsigned char *, long long, long long, unsigned) = nullptr;
  void *(*malloc64)(unsigned long long) = nullptr;
  void (*free)(void *) = nullptr;
  int (*totalChanges)(sqlite3 *) = nullptr;
  int (*autocommit)(sqlite3 *) = nullptr;
  sqlite3_backup *(*backupInit)(sqlite3 *, const char *, sqlite3 *, const char *) = nullptr;
  int (*backupStep)(sqlite3_backup *, int) = nullptr;
  int (*backupFinish)(sqlite3_backup *) = nullptr;
  int (*openMemory)(const char *, sqlite3 **) = nullptr;
  int (*closeDb)(sqlite3 *) = nullptr;
  bool loaded = false;
};

template <typename F>
void assign(F &f, void *p) {
  std::memcpy(&f, &p, sizeof f);
}

void *findSymbol(void *handle, const char *name) {
  void *p = handle ? dlsym(handle, name) : nullptr;
  return p ? p : dlsym(RTLD_DEFAULT, name);
}

const SqliteApi &api() {
  static SqliteApi a;
  if (a.loaded)
    return a;
  QList<void *> handles;
  for (const QString &base : QCoreApplication::libraryPaths()) {
    for (const char *file : {"/sqldrivers/libqsqlite.so", "/sqldrivers/libqsqlite.dylib"}) {
      const QString path = base + QString::fromLatin1(file);
      if (QFileInfo::exists(path)) {
        void *h = dlopen(QFile::encodeName(path).constData(), RTLD_NOW | RTLD_NOLOAD);
        if (h)
          handles.append(h);
      }
    }
  }
  handles.append(nullptr);

  auto load = [&](void *h) {
    SqliteApi t;
    assign(t.serialize, findSymbol(h, "sqlite3_serialize"));
    assign(t.deserialize, findSymbol(h, "sqlite3_deserialize"));
    assign(t.malloc64, findSymbol(h, "sqlite3_malloc64"));
    assign(t.free, findSymbol(h, "sqlite3_free"));
    assign(t.totalChanges, findSymbol(h, "sqlite3_total_changes"));
    assign(t.autocommit, findSymbol(h, "sqlite3_get_autocommit"));
    assign(t.backupInit, findSymbol(h, "sqlite3_backup_init"));
    assign(t.backupStep, findSymbol(h, "sqlite3_backup_step"));
    assign(t.backupFinish, findSymbol(h, "sqlite3_backup_finish"));
    assign(t.openMemory, findSymbol(h, "sqlite3_open"));
    assign(t.closeDb, findSymbol(h, "sqlite3_close"));
    if (t.serialize && t.deserialize && t.malloc64 && t.free && t.totalChanges && t.autocommit && t.backupInit &&
        t.backupStep && t.backupFinish && t.openMemory && t.closeDb) {
      t.loaded = true;
      a = t;
    }
  };
  for (void *h : handles) {
    load(h);
    if (a.loaded)
      break;
  }
  if (!a.loaded) {
    // Last resort: the system SQLite library.
#ifdef __APPLE__
    const QList<const char *> names = {"libsqlite3.dylib", "/usr/lib/libsqlite3.dylib"};
#else
    const QList<const char *> names = {"libsqlite3.so.0", "libsqlite3.so"};
#endif
    for (const char *name : names) {
      void *h = dlopen(name, RTLD_NOW | RTLD_LOCAL);
      if (h) {
        load(h);
        if (a.loaded)
          break;
      }
    }
  }
  return a;
}

sqlite3 *native(const QSqlDatabase &db) {
  if (!db.isOpen() || !db.driver())
    return nullptr;
  const QVariant v = db.driver()->handle();
  if (!v.isValid() || QByteArray(v.typeName()) != "sqlite3*")
    return nullptr;
  return *static_cast<sqlite3 *const *>(v.constData());
}

constexpr int kMagicBytes = 8;
constexpr int kStreamHeaderBytes = crypto_secretstream_xchacha20poly1305_HEADERBYTES;
constexpr int kPrefixBytes = kMagicBytes + 8 + 8 + crypto_pwhash_SALTBYTES;
constexpr int kHeaderBytes = kPrefixBytes + kStreamHeaderBytes;
constexpr qint64 kMaxFileBytes = qint64(512) * 1024 * 1024;
constexpr unsigned long long kOps = crypto_pwhash_OPSLIMIT_INTERACTIVE;
constexpr size_t kMem = crypto_pwhash_MEMLIMIT_INTERACTIVE;
const char kMagic[kMagicBytes] = {'Z', 'L', 'E', 'D', 'G', 'E', 'R', '1'};

unsigned char *u(QByteArray &b) { return reinterpret_cast<unsigned char *>(b.data()); }
const unsigned char *cu(const QByteArray &b) { return reinterpret_cast<const unsigned char *>(b.constData()); }

void put64(QByteArray &b, int offset, quint64 v) { qToBigEndian<quint64>(v, b.data() + offset); }
quint64 get64(const QByteArray &b, int offset) { return qFromBigEndian<quint64>(b.constData() + offset); }

bool derive(const QString &password, const unsigned char *salt, unsigned char *key) {
  if (sodium_init() < 0)
    return false;
  QByteArray pw = password.toUtf8();
  const int rc = crypto_pwhash(key, crypto_secretstream_xchacha20poly1305_KEYBYTES, pw.constData(),
                               static_cast<unsigned long long>(pw.size()), salt, kOps, kMem,
                               crypto_pwhash_ALG_ARGON2ID13);
  sodium_memzero(pw.data(), static_cast<size_t>(pw.size()));
  return rc == 0;
}

bool atomicWrite(const QString &path, const QByteArray &data, QString *error) {
  QSaveFile f(path);
  f.setDirectWriteFallback(false);
  if (!f.open(QIODevice::WriteOnly)) {
    *error = f.errorString();
    return false;
  }
  if (!f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
      f.write(data) != data.size() || !f.commit()) {
    *error = f.errorString();
    f.cancelWriting();
    return false;
  }
  return true;
}

// Writes an encrypted backup without ever replacing an existing file.
bool writeNewBackup(const QString &path, const QByteArray &data, bool *exists, QString *error) {
  *exists = false;
  QTemporaryFile f(QFileInfo(path).dir().filePath(QStringLiteral(".zledger-pre-upgrade-XXXXXX")));
  if (!f.open()) {
    *error = f.errorString();
    return false;
  }
  if (!f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
      f.write(data) != data.size() || !f.flush()) {
    *error = f.errorString();
    return false;
  }
  const QByteArray from = QFile::encodeName(f.fileName());
  const QByteArray to = QFile::encodeName(path);
  if (::fsync(f.handle()) != 0) {
    *error = QString::fromLocal8Bit(std::strerror(errno));
    return false;
  }
  // link() fails if the destination already exists, including a dangling symlink.
  if (::link(from.constData(), to.constData()) == 0)
    return true;
  if (errno == EEXIST) {
    *exists = true;
    return false;
  }
  if (errno == EPERM || errno == EOPNOTSUPP || errno == ENOSYS || errno == EXDEV) {
    // Some filesystems (for example exFAT) have no hard links. Create the
    // destination exclusively instead.
    const int fd = ::open(to.constData(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
      if (errno == EEXIST) {
        *exists = true;
        return false;
      }
      *error = QString::fromLocal8Bit(std::strerror(errno));
      return false;
    }
    qint64 written = 0;
    bool ok = true;
    while (written < data.size()) {
      const ssize_t n = ::write(fd, data.constData() + written, static_cast<size_t>(data.size() - written));
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0) {
        ok = false;
        break;
      }
      written += n;
    }
    if (ok && ::fsync(fd) != 0)
      ok = false;
    const int savedErrno = errno;
    if (::close(fd) != 0)
      ok = false;
    if (!ok) {
      *error = QString::fromLocal8Bit(std::strerror(savedErrno));
      ::unlink(to.constData());
    }
    return ok;
  }
  *error = QString::fromLocal8Bit(std::strerror(errno));
  return false;
}

const QString kDecryptError =
    QStringLiteral("Wrong password, or the ledger file is damaged or has been changed.");

} // namespace

bool Database::lockFile(const QString &path) {
  m_lockFile = std::make_unique<QLockFile>(path + QStringLiteral(".lock"));
  m_lockFile->setStaleLockTime(0);
  if (!m_lockFile->tryLock(0)) {
    m_lockFile.reset();
    setError(QStringLiteral("This ledger is already open in another zledger window, or its folder is not writable."));
    return false;
  }
  return true;
}

void Database::attachEncryptedPath(const QString &path) { m_encryptedPath = path; }

void Database::wipeKey() {
  sodium_memzero(m_key.data(), m_key.size());
  sodium_memzero(m_salt.data(), m_salt.size());
}

int Database::changeCount() {
  sqlite3 *h = native(m_db);
  const auto &a = api();
  return h && a.loaded ? a.totalChanges(h) : 0;
}

bool Database::createEncrypted(const QString &path, const QString &password) {
  close();
  m_encryptedPath = path;
  if (password.isEmpty()) {
    setError(QStringLiteral("A password is required."));
    return false;
  }
  if (!lockFile(path))
    return false;
  if (QFileInfo::exists(path)) {
    m_lockFile.reset();
    setError(QStringLiteral("A ledger already exists at this location."));
    return false;
  }
  if (!openConnection() || !migrate()) {
    const QString error = m_error;
    closeConnection();
    m_lockFile.reset();
    setError(error);
    return false;
  }
  if (sodium_init() < 0 || !api().loaded || !native(m_db)) {
    closeConnection();
    m_lockFile.reset();
    setError(QStringLiteral("SQLite or libsodium does not support encrypted in-memory databases."));
    return false;
  }
  randombytes_buf(m_salt.data(), m_salt.size());
  if (!derive(password, m_salt.data(), m_key.data())) {
    closeConnection();
    wipeKey();
    m_lockFile.reset();
    setError(QStringLiteral("Could not derive the encryption key."));
    return false;
  }
  m_encrypted = true;
  m_deferCreate = true;
  startAutosave();
  return true;
}

bool Database::finishCreation() {
  if (!m_encrypted)
    return false;
  if (!save(true))
    return false;
  m_deferCreate = false;
  return true;
}

bool Database::unlockEncrypted(const QString &path, const QString &password) {
  close();
  m_encryptedPath = path;
  if (!lockFile(path))
    return false;

  auto fail = [&](const QString &message) {
    closeConnection();
    wipeKey();
    m_encrypted = false;
    m_lockFile.reset();
    setError(message);
    return false;
  };

  m_unlockRejected = false;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return fail(QStringLiteral("Cannot read the ledger file: %1").arg(f.errorString()));
  if (f.size() > kMaxFileBytes)
    return fail(kDecryptError);
  const QByteArray data = f.readAll();
  f.close();
  m_unlockRejected = true;
  // Any malformed, wrong-key or tampered content counts as a failed attempt.
  if (data.size() < kHeaderBytes + crypto_secretstream_xchacha20poly1305_ABYTES ||
      std::memcmp(data.constData(), kMagic, kMagicBytes) != 0 ||
      get64(data, 8) != kOps || get64(data, 16) != kMem)
    return fail(kDecryptError);

  std::memcpy(m_salt.data(), data.constData() + 24, m_salt.size());
  if (!derive(password, m_salt.data(), m_key.data()))
    { m_unlockRejected = false; return fail(QStringLiteral("Could not derive the encryption key.")); }

  crypto_secretstream_xchacha20poly1305_state state;
  if (crypto_secretstream_xchacha20poly1305_init_pull(&state, cu(data) + kPrefixBytes, m_key.data()) != 0) {
    sodium_memzero(&state, sizeof state);
    return fail(kDecryptError);
  }
  const qint64 cipherLen = data.size() - kHeaderBytes;
  const qint64 plainLen = cipherLen - crypto_secretstream_xchacha20poly1305_ABYTES;

  if (!openConnection())
    { m_unlockRejected = false; return fail(m_error); }
  const auto &a = api();
  sqlite3 *h = native(m_db);
  if (!a.loaded || !h) {
    sodium_memzero(&state, sizeof state);
    { m_unlockRejected = false; return fail(QStringLiteral("SQLite does not support encrypted in-memory databases.")); }
  }
  if (plainLen <= 0) {
    sodium_memzero(&state, sizeof state);
    return fail(kDecryptError);
  }
  auto *plain = static_cast<unsigned char *>(a.malloc64(static_cast<unsigned long long>(plainLen)));
  if (!plain) {
    sodium_memzero(&state, sizeof state);
    { m_unlockRejected = false; return fail(QStringLiteral("Out of memory.")); }
  }
  unsigned long long outLen = 0;
  unsigned char tag = 0;
  const int rc = crypto_secretstream_xchacha20poly1305_pull(
      &state, plain, &outLen, &tag, cu(data) + kHeaderBytes, static_cast<unsigned long long>(cipherLen),
      cu(data), kPrefixBytes);
  sodium_memzero(&state, sizeof state);
  if (rc != 0 || tag != crypto_secretstream_xchacha20poly1305_TAG_FINAL ||
      outLen != static_cast<unsigned long long>(plainLen)) {
    sodium_memzero(plain, static_cast<size_t>(plainLen));
    a.free(plain);
    return fail(kDecryptError);
  }

  const int d = a.deserialize(h, "main", plain, plainLen, plainLen,
                              1u /* FREEONCLOSE */ | 2u /* RESIZEABLE */);
  if (d != 0)
    return fail(kDecryptError);
  if (!exec(QStringLiteral("PRAGMA foreign_keys = ON")) ||
      !exec(QStringLiteral("PRAGMA temp_store = MEMORY")))
    { m_unlockRejected = false; return fail(m_error); }

  const int oldVersion = schemaVersion();
  const bool upgrading = oldVersion >= 0 && oldVersion < kSchemaVersion;
  if (upgrading) {
    // Copy the original ciphertext; never write a plaintext ledger to disk.
    // The name records the schema being migrated from, as in earlier versions.
    const QString base = path + QStringLiteral(".pre-schema-%1").arg(oldVersion);
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'"));
    const auto candidate = [&](int n) {
      if (n == 0)
        return base + QStringLiteral(".bak");
      if (n == 1)
        return base + QLatin1Char('-') + stamp + QStringLiteral(".bak");
      return base + QLatin1Char('-') + stamp + QLatin1Char('-') + QString::number(n) + QStringLiteral(".bak");
    };
    bool saved = false;
    for (int n = 0; !saved; ++n) {
      const QString backup = candidate(n);
      if (QFileInfo::exists(backup) || QFileInfo(backup).isSymLink())
        continue;
      bool exists = false;
      QString error;
      saved = writeNewBackup(backup, data, &exists, &error);
      if (!saved && !exists) {
        m_unlockRejected = false;
        return fail(QStringLiteral("Cannot back up the ledger before upgrading it: %1").arg(error));
      }
    }
  }

  if (!migrate())
    { m_unlockRejected = false; return fail(m_error); }
  m_encrypted = true;
  m_deferCreate = false;
  m_savedChanges = changeCount();
  if (upgrading && !save(true)) {
    m_unlockRejected = false;
    return fail(m_error);
  }
  startAutosave();
  return true;
}

QByteArray Database::encryptedLedgerSalt(const QString &path) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return {};
  const QByteArray head = f.read(kPrefixBytes);
  if (head.size() < kPrefixBytes || std::memcmp(head.constData(), kMagic, kMagicBytes) != 0)
    return {};
  return head.mid(24, crypto_pwhash_SALTBYTES);
}

bool Database::openEncryptedReadOnly(const QString &path, const QString &password, int *schemaOnDisk) {
  close();
  m_encryptedPath.clear();
  m_unlockRejected = false;
  auto fail = [&](const QString &message) {
    closeConnection();
    wipeKey();
    m_encrypted = false;
    m_deferCreate = false;
    setError(message);
    return false;
  };

  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return fail(QStringLiteral("Cannot read the ledger file: %1").arg(f.errorString()));
  if (f.size() > kMaxFileBytes)
    return fail(kDecryptError);
  QByteArray data = f.readAll();
  f.close();
  m_unlockRejected = true;
  if (data.size() < kHeaderBytes + crypto_secretstream_xchacha20poly1305_ABYTES ||
      std::memcmp(data.constData(), kMagic, kMagicBytes) != 0 ||
      get64(data, 8) != kOps || get64(data, 16) != kMem)
    return fail(QStringLiteral("Not a zledger ledger file, or the file is damaged."));

  std::memcpy(m_salt.data(), data.constData() + 24, m_salt.size());
  if (!derive(password, m_salt.data(), m_key.data())) {
    m_unlockRejected = false;
    return fail(QStringLiteral("Could not derive the encryption key."));
  }

  crypto_secretstream_xchacha20poly1305_state state;
  if (crypto_secretstream_xchacha20poly1305_init_pull(&state, cu(data) + kPrefixBytes, m_key.data()) != 0) {
    sodium_memzero(&state, sizeof state);
    return fail(kDecryptError);
  }
  const qint64 cipherLen = data.size() - kHeaderBytes;
  const qint64 plainLen = cipherLen - crypto_secretstream_xchacha20poly1305_ABYTES;
  if (plainLen <= 0) {
    sodium_memzero(&state, sizeof state);
    return fail(kDecryptError);
  }
  if (!openConnection()) {
    sodium_memzero(&state, sizeof state);
    m_unlockRejected = false;
    return fail(m_error);
  }
  const auto &a = api();
  sqlite3 *h = native(m_db);
  if (!a.loaded || !h) {
    sodium_memzero(&state, sizeof state);
    m_unlockRejected = false;
    return fail(QStringLiteral("SQLite does not support encrypted in-memory databases."));
  }
  auto *plain = static_cast<unsigned char *>(a.malloc64(static_cast<unsigned long long>(plainLen)));
  if (!plain) {
    sodium_memzero(&state, sizeof state);
    m_unlockRejected = false;
    return fail(QStringLiteral("Out of memory."));
  }
  unsigned long long outLen = 0;
  unsigned char tag = 0;
  const int rc = crypto_secretstream_xchacha20poly1305_pull(
      &state, plain, &outLen, &tag, cu(data) + kHeaderBytes, static_cast<unsigned long long>(cipherLen),
      cu(data), kPrefixBytes);
  sodium_memzero(&state, sizeof state);
  if (rc != 0 || tag != crypto_secretstream_xchacha20poly1305_TAG_FINAL ||
      outLen != static_cast<unsigned long long>(plainLen)) {
    sodium_memzero(plain, static_cast<size_t>(plainLen));
    a.free(plain);
    return fail(kDecryptError);
  }
  const int d = a.deserialize(h, "main", plain, plainLen, plainLen, 1u /* FREEONCLOSE */ | 2u /* RESIZEABLE */);
  if (d != 0)
    return fail(kDecryptError);
  if (!exec(QStringLiteral("PRAGMA foreign_keys = ON")) || !exec(QStringLiteral("PRAGMA temp_store = MEMORY"))) {
    m_unlockRejected = false;
    return fail(m_error);
  }

  const int version = schemaVersion();
  if (schemaOnDisk)
    *schemaOnDisk = version;
  if (version < 1)
    return fail(QStringLiteral("The file does not contain a readable ledger."));
  if (version > kSchemaVersion)
    return fail(QStringLiteral("This ledger uses schema version %1, but this zledger only supports up to %2.")
                    .arg(version)
                    .arg(kSchemaVersion));
  // Mark as encrypted with creation deferred, so close() never saves, and
  // migrate only in memory. No autosave timer is started.
  m_encrypted = true;
  m_deferCreate = true;
  if (!migrate()) {
    m_unlockRejected = false;
    return fail(m_error);
  }
  m_savedChanges = changeCount();
  m_unlockRejected = false;
  return true;
}

bool Database::save(bool force) {
  if (!m_encrypted || !m_db.isOpen())
    return false;
  const int changes = changeCount();
  if (!force && changes == m_savedChanges)
    return true;
  const auto &a = api();
  sqlite3 *h = native(m_db);
  if (!h || !a.loaded) {
    setError(QStringLiteral("Cannot access the in-memory database."));
    return false;
  }
  if (!a.autocommit(h)) {
    setError(QStringLiteral("Cannot save while a database transaction is open."));
    return false;
  }

  long long size = 0;
  unsigned char *plain = a.serialize(h, "main", &size, 0);
  if (!plain || size <= 0) {
    if (plain)
      a.free(plain);
    setError(QStringLiteral("Could not serialize the ledger."));
    return false;
  }

  QByteArray out(kHeaderBytes + static_cast<qsizetype>(size) + crypto_secretstream_xchacha20poly1305_ABYTES,
                 Qt::Uninitialized);
  std::memcpy(out.data(), kMagic, kMagicBytes);
  put64(out, 8, kOps);
  put64(out, 16, kMem);
  std::memcpy(out.data() + 24, m_salt.data(), m_salt.size());

  crypto_secretstream_xchacha20poly1305_state state;
  const int initRc = crypto_secretstream_xchacha20poly1305_init_push(&state, u(out) + kPrefixBytes, m_key.data());
  const int rc = crypto_secretstream_xchacha20poly1305_push(
      &state, u(out) + kHeaderBytes, nullptr, plain, static_cast<unsigned long long>(size), cu(out),
      kPrefixBytes, crypto_secretstream_xchacha20poly1305_TAG_FINAL);
  sodium_memzero(&state, sizeof state);
  sodium_memzero(plain, static_cast<size_t>(size));
  a.free(plain);
  if (initRc != 0 || rc != 0) {
    setError(QStringLiteral("Could not encrypt the ledger."));
    return false;
  }
  QString error;
  if (!atomicWrite(m_encryptedPath, out, &error)) {
    setError(QStringLiteral("Could not save the encrypted ledger: %1").arg(error));
    return false;
  }
  m_savedChanges = changes;
  return true;
}

void Database::persistChange() {
  if (m_encrypted && !m_deferCreate)
    save(false);
}

void Database::startAutosave() {
  if (!QCoreApplication::instance())
    return;
  m_autosave = std::make_unique<QTimer>();
  m_autosave->setInterval(1000);
  QObject::connect(m_autosave.get(), &QTimer::timeout, [this] { persistChange(); });
  m_autosave->start();
}

bool Database::rekey(const QString &newPassword) {
  if (!m_encrypted)
    return true;
  const auto oldKey = m_key;
  const auto oldSalt = m_salt;
  auto restore = [&] {
    m_key = oldKey;
    m_salt = oldSalt;
  };
  randombytes_buf(m_salt.data(), m_salt.size());
  bool ok = derive(newPassword, m_salt.data(), m_key.data()) && save(true);
  if (!ok)
    restore();
  // oldKey and oldSalt are copies; the const qualifier prevents wiping them
  // directly, so wipe through const_cast on our own stack copies.
  sodium_memzero(const_cast<unsigned char *>(oldKey.data()), oldKey.size());
  sodium_memzero(const_cast<unsigned char *>(oldSalt.data()), oldSalt.size());
  return ok;
}

Database::Lockout Database::externalLockout() const {
  Lockout l;
  if (m_encryptedPath.isEmpty())
    return l;
  QFile f(m_encryptedPath + QStringLiteral(".lockout"));
  if (!f.open(QIODevice::ReadOnly))
    return l;
  const QList<QByteArray> parts = f.read(1024).trimmed().split(' ');
  if (parts.size() == 3) {
    l.failedAttempts = qMax(0, parts.at(0).toInt());
    l.lockedUntil = qMax<qint64>(0, parts.at(1).toLongLong());
    l.lastFailureAt = qMax<qint64>(0, parts.at(2).toLongLong());
  }
  return l;
}

bool Database::setExternalLockout(const Lockout &l) {
  if (m_encryptedPath.isEmpty())
    return false;
  const QByteArray data = QByteArray::number(l.failedAttempts) + ' ' + QByteArray::number(l.lockedUntil) + ' ' +
                          QByteArray::number(l.lastFailureAt) + '\n';
  return atomicWrite(m_encryptedPath + QStringLiteral(".lockout"), data, &m_error);
}

void Database::wipeSqliteMemory() {
  sqlite3 *h = native(m_db);
  const auto &a = api();
  if (!h || !a.loaded || !a.autocommit(h))
    return;
  long long size = 0;
  unsigned char *memory = a.serialize(h, "main", &size, 1u /* SQLITE_SERIALIZE_NOCOPY */);
  if (memory && size > 0)
    sodium_memzero(memory, static_cast<size_t>(size));
}



// ---- Backup support (0.4.0) ----------------------------------------------
// Consistent snapshot through SQLite's online backup API into a temporary
// in-memory database, then serialized. Plaintext never touches disk.
bool Database::snapshotPlain(QByteArray &out) {
  out.clear();
  const auto &a = api();
  sqlite3 *src = native(m_db);
  if (!m_db.isOpen() || !src || !a.loaded || !a.backupInit || !a.openMemory) {
    setError(QStringLiteral("SQLite does not support in-memory snapshots."));
    return false;
  }
  if (!a.autocommit(src)) {
    setError(QStringLiteral("Cannot back up while a database transaction is open."));
    return false;
  }
  sqlite3 *dest = nullptr;
  if (a.openMemory(":memory:", &dest) != 0 || !dest) {
    if (dest)
      a.closeDb(dest);
    setError(QStringLiteral("Could not create the in-memory snapshot."));
    return false;
  }
  bool ok = false;
  sqlite3_backup *b = a.backupInit(dest, "main", src, "main");
  if (b) {
    const int rc = a.backupStep(b, -1);
    const int fin = a.backupFinish(b);
    ok = rc == 101 /* SQLITE_DONE */ && fin == 0;
  }
  long long size = 0;
  unsigned char *plain = ok ? a.serialize(dest, "main", &size, 0) : nullptr;
  if (plain && size > 0) {
    out = QByteArray(reinterpret_cast<const char *>(plain), static_cast<qsizetype>(size));
    sodium_memzero(plain, static_cast<size_t>(size));
    a.free(plain);
  } else {
    if (plain)
      a.free(plain);
    ok = false;
  }
  a.closeDb(dest);
  if (!ok) {
    out.clear();
    setError(QStringLiteral("Could not snapshot the ledger."));
  }
  return ok;
}

bool Database::currentKeyMaterial(QByteArray &key, QByteArray &salt) const {
  if (!m_encrypted || !m_db.isOpen())
    return false;
  key = QByteArray(reinterpret_cast<const char *>(m_key.data()), static_cast<qsizetype>(m_key.size()));
  salt = QByteArray(reinterpret_cast<const char *>(m_salt.data()), static_cast<qsizetype>(m_salt.size()));
  return true;
}

bool Database::adoptPlainImage(const QByteArray &plain) {
  const auto &a = api();
  sqlite3 *h = native(m_db);
  if (!m_db.isOpen() || !h || !a.loaded || plain.isEmpty()) {
    setError(QStringLiteral("Cannot load the backup image."));
    return false;
  }
  auto *copy = static_cast<unsigned char *>(a.malloc64(static_cast<unsigned long long>(plain.size())));
  if (!copy) {
    setError(QStringLiteral("Out of memory."));
    return false;
  }
  std::memcpy(copy, plain.constData(), static_cast<size_t>(plain.size()));
  const int d = a.deserialize(h, "main", copy, plain.size(), plain.size(), 1u | 2u);
  if (d != 0) {
    setError(QStringLiteral("The backup does not contain a readable ledger."));
    return false;
  }
  if (!exec(QStringLiteral("PRAGMA foreign_keys = ON")) || !exec(QStringLiteral("PRAGMA temp_store = MEMORY")))
    return false;
  return true;
}

bool Database::migrateIfOlder() {
  const int v = schemaVersion();
  if (v < 0) {
    setError(QStringLiteral("The backup does not contain a readable ledger."));
    return false;
  }
  if (v > kSchemaVersion) {
    setError(QStringLiteral("This backup uses ledger schema version %1, but this zledger only supports up to %2. "
                            "Update zledger to restore it.")
                 .arg(v)
                 .arg(kSchemaVersion));
    return false;
  }
  return migrate();
}

QByteArray Database::serializePlain() {
  const auto &a = api();
  sqlite3 *h = native(m_db);
  if (!h || !a.loaded)
    return {};
  long long size = 0;
  unsigned char *plain = a.serialize(h, "main", &size, 0);
  if (!plain || size <= 0) {
    if (plain)
      a.free(plain);
    return {};
  }
  QByteArray out(reinterpret_cast<const char *>(plain), static_cast<qsizetype>(size));
  sodium_memzero(plain, static_cast<size_t>(size));
  a.free(plain);
  return out;
}

bool Database::deriveKeyFor(const QString &password, const QByteArray &salt, QByteArray &key) {
  if (salt.size() != crypto_pwhash_SALTBYTES)
    return false;
  key = QByteArray(crypto_secretstream_xchacha20poly1305_KEYBYTES, Qt::Uninitialized);
  if (!derive(password, cu(salt), u(key))) {
    key.clear();
    return false;
  }
  return true;
}

QByteArray Database::encryptLedgerImage(const QByteArray &plain, const QByteArray &key, const QByteArray &salt) {
  if (plain.isEmpty() || key.size() != crypto_secretstream_xchacha20poly1305_KEYBYTES ||
      salt.size() != crypto_pwhash_SALTBYTES)
    return {};
  QByteArray out(kHeaderBytes + plain.size() + crypto_secretstream_xchacha20poly1305_ABYTES, Qt::Uninitialized);
  std::memcpy(out.data(), kMagic, kMagicBytes);
  put64(out, 8, kOps);
  put64(out, 16, kMem);
  std::memcpy(out.data() + 24, salt.constData(), static_cast<size_t>(salt.size()));
  crypto_secretstream_xchacha20poly1305_state state;
  const int initRc = crypto_secretstream_xchacha20poly1305_init_push(&state, u(out) + kPrefixBytes, cu(key));
  const int rc = crypto_secretstream_xchacha20poly1305_push(
      &state, u(out) + kHeaderBytes, nullptr, cu(plain), static_cast<unsigned long long>(plain.size()), cu(out),
      kPrefixBytes, crypto_secretstream_xchacha20poly1305_TAG_FINAL);
  sodium_memzero(&state, sizeof state);
  if (initRc != 0 || rc != 0)
    return {};
  return out;
}

bool Database::replaceLiveWith(const QByteArray &ledgerFile, const QString &password) {
  if (!m_encrypted || m_encryptedPath.isEmpty()) {
    setError(QStringLiteral("No encrypted ledger is open."));
    return false;
  }
  QString error;
  if (!atomicWrite(m_encryptedPath, ledgerFile, &error)) {
    setError(QStringLiteral("Could not write the restored ledger: %1").arg(error));
    return false;
  }
  const QString path = m_encryptedPath;
  // Do not save the old in-memory ledger over the restored file.
  m_encrypted = false;
  close();
  return unlockEncrypted(path, password);
}

} // namespace zledger
