#include "Backup.hpp"

#include "FakeQuoteProvider.hpp"
#include "QuoteService.hpp"
#include "Valuation.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QVariant>
#include <algorithm>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimeZone>
#include <QTimer>
#include <QtEndian>
#include <sodium.h>

#include <cerrno>
#include <cstring>
#include <QStorageInfo>

#include "version.hpp"

namespace zledger {
namespace {

constexpr int kMagicBytes = 8;
const char kBackupMagic[kMagicBytes] = {'Z', 'L', 'B', 'A', 'C', 'K', '0', '1'};
constexpr int kFixedPrefix = 8 + 4 + 4 + 8 + 2; // through the app version length
constexpr int kCryptoBytes = 8 + 8 + 16 + crypto_secretstream_xchacha20poly1305_HEADERBYTES;
constexpr qint64 kMaxBackupBytes = qint64(512) * 1024 * 1024;
constexpr quint64 kOps = crypto_pwhash_OPSLIMIT_INTERACTIVE;
constexpr quint64 kMem = crypto_pwhash_MEMLIMIT_INTERACTIVE;

const QRegularExpression &namePattern() {
  static const QRegularExpression re(
      QStringLiteral("^zledger-([0-9]{8})-([0-9]{6})-([0-9]{3})(?:-([2-9]|[1-9][0-9]+))?\\.zledger-backup$"));
  return re;
}

unsigned char *u(QByteArray &b) { return reinterpret_cast<unsigned char *>(b.data()); }
const unsigned char *cu(const QByteArray &b) { return reinterpret_cast<const unsigned char *>(b.constData()); }

void append32(QByteArray &b, quint32 v) {
  char buf[4];
  qToBigEndian<quint32>(v, buf);
  b.append(buf, 4);
}
void append64(QByteArray &b, quint64 v) {
  char buf[8];
  qToBigEndian<quint64>(v, buf);
  b.append(buf, 8);
}
void append16(QByteArray &b, quint16 v) {
  char buf[2];
  qToBigEndian<quint16>(v, buf);
  b.append(buf, 2);
}

bool atomicWrite(const QString &path, const QByteArray &data, QString *error, QFileDevice::FileError *fileError = nullptr,
                 int *osError = nullptr) {
  QSaveFile f(path);
  f.setDirectWriteFallback(false);
  auto fail = [&](int code) {
    if (error)
      *error = f.errorString();
    if (fileError)
      *fileError = f.error();
    if (osError)
      *osError = code;
    return false;
  };
  errno = 0;
  if (!f.open(QIODevice::WriteOnly))
    return fail(errno);
  if (!f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) || f.write(data) != data.size() ||
      !f.commit()) {
    const int code = errno;
    fail(code);
    f.cancelWriting();
    return false;
  }
  return true;
}

QString cleanAbsolute(const QString &path) {
  const QFileInfo info(path);
  const QString canonical = info.canonicalFilePath();
  if (!canonical.isEmpty())
    return QDir::cleanPath(canonical);
  // Not created yet: resolve the nearest existing parent.
  QDir d(info.absoluteFilePath());
  QString tail;
  QString current = d.absolutePath();
  while (!QFileInfo::exists(current)) {
    const QFileInfo c(current);
    const QString parent = c.absolutePath();
    if (parent == current)
      break;
    tail = tail.isEmpty() ? c.fileName() : c.fileName() + QLatin1Char('/') + tail;
    current = parent;
  }
  const QString base = QFileInfo(current).canonicalFilePath();
  return QDir::cleanPath((base.isEmpty() ? current : base) + (tail.isEmpty() ? QString() : QLatin1Char('/') + tail));
}

bool isWithin(const QString &child, const QString &parent) {
  if (child == parent)
    return true;
  return child.startsWith(parent.endsWith(QLatin1Char('/')) ? parent : parent + QLatin1Char('/'));
}

} // namespace

void Backup::Opened::wipe() {
  if (!plain.isEmpty())
    sodium_memzero(plain.data(), static_cast<size_t>(plain.size()));
  if (!key.isEmpty())
    sodium_memzero(key.data(), static_cast<size_t>(key.size()));
  plain.clear();
  key.clear();
}

QString Backup::fileName(const QDateTime &localTime) {
  return QStringLiteral("zledger-%1.zledger-backup").arg(localTime.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
}

QDateTime Backup::fileNameTime(const QString &name) {
  const auto m = namePattern().match(name);
  if (!m.hasMatch())
    return {};
  const QDate d = QDate::fromString(m.captured(1), QStringLiteral("yyyyMMdd"));
  QTime t = QTime::fromString(m.captured(2), QStringLiteral("HHmmss"));
  if (!d.isValid() || !t.isValid())
    return {};
  t = t.addMSecs(m.captured(3).toInt());
  return QDateTime(d, t, QTimeZone::systemTimeZone());
}

bool Backup::isBackupFileName(const QString &name) { return fileNameTime(name).isValid(); }

int Backup::fileNameSuffix(const QString &name) {
  const auto m = namePattern().match(name);
  if (!m.hasMatch())
    return 0;
  return m.captured(4).isEmpty() ? 1 : m.captured(4).toInt();
}

QString Backup::contentFingerprint(Database &db) {
  if (!db.isOpen())
    return {};
  crypto_generichash_state st;
  crypto_generichash_init(&st, nullptr, 0, 32);
  auto add = [&](const QByteArray &b) {
    const quint64 n = static_cast<quint64>(b.size());
    crypto_generichash_update(&st, reinterpret_cast<const unsigned char *>(&n), sizeof n);
    crypto_generichash_update(&st, reinterpret_cast<const unsigned char *>(b.constData()),
                              static_cast<unsigned long long>(b.size()));
  };
  add(QByteArray::number(db.schemaVersion()));
  const QStringList tables = {QStringLiteral("accounts"),        QStringLiteral("bank_entries"),
                              QStringLiteral("transfers"),      QStringLiteral("brokerage_entries"),
                              QStringLiteral("quotes"),         QStringLiteral("price_history"),
                              QStringLiteral("price_gap_checks"), QStringLiteral("auth_user"),
                              QStringLiteral("settings")};
  for (const QString &table : tables) {
    add(table.toUtf8());
    QString sql = QStringLiteral("SELECT * FROM %1 ORDER BY rowid").arg(table);
    if (table == QLatin1String("settings"))
      sql = QStringLiteral("SELECT key, value FROM settings WHERE key NOT LIKE 'backup!_%' ESCAPE '!' AND key NOT LIKE 'server!_cache!_%' ESCAPE '!' ORDER BY key");
    else if (table == QLatin1String("price_history") || table == QLatin1String("price_gap_checks"))
      sql = QStringLiteral("SELECT * FROM %1 ORDER BY 1, 2, 3").arg(table);
    else if (table == QLatin1String("quotes"))
      sql = QStringLiteral("SELECT * FROM quotes ORDER BY symbol");
    QSqlQuery q(db.db());
    if (!q.exec(sql))
      continue;
    const int cols = q.record().count();
    while (q.next()) {
      for (int c = 0; c < cols; ++c) {
        const QVariant v = q.value(c);
        add(v.isNull() ? QByteArray("N") : QByteArray("V") + v.toByteArray());
      }
      add(QByteArray("R"));
    }
  }
  unsigned char out[32];
  crypto_generichash_final(&st, out, sizeof out);
  return QString::fromLatin1(QByteArray(reinterpret_cast<char *>(out), 32).toHex());
}

bool Backup::changedSinceLastBackup(Database &db) {
  if (!db.isOpen())
    return false;
  const QString saved = db.setting(QLatin1String(kFingerprintSetting));
  return saved.isEmpty() || saved != contentFingerprint(db);
}

bool Backup::isBackupImage(const QByteArray &bytes) {
  if (bytes.size() < kFixedPrefix + kCryptoBytes + crypto_secretstream_xchacha20poly1305_ABYTES)
    return false;
  return std::memcmp(bytes.constData(), kBackupMagic, kMagicBytes) == 0;
}

bool Backup::makeBackupBytes(Database &db, const QDateTime &createdUtc, const QString &appVersion, QByteArray &out,
                             QString *error) {
  out.clear();
  auto fail = [&](const QString &e) {
    if (error)
      *error = e;
    return false;
  };
  if (!db.isEncrypted() || !db.isOpen())
    return fail(QStringLiteral("The ledger is not open."));
  QByteArray plain;
  if (!db.snapshotPlain(plain))
    return fail(db.lastError());
  QByteArray key, salt;
  if (!db.currentKeyMaterial(key, salt)) {
    sodium_memzero(plain.data(), static_cast<size_t>(plain.size()));
    return fail(QStringLiteral("The ledger is not open."));
  }
  const int schema = db.schemaVersion();

  const QByteArray app = appVersion.toUtf8().left(255);
  QByteArray header;
  header.append(kBackupMagic, kMagicBytes);
  append32(header, static_cast<quint32>(kFormatVersion));
  append32(header, static_cast<quint32>(schema));
  append64(header, static_cast<quint64>(createdUtc.toUTC().toSecsSinceEpoch()));
  append16(header, static_cast<quint16>(app.size()));
  header.append(app);
  append64(header, kOps);
  append64(header, kMem);
  header.append(salt);

  out = header;
  const qsizetype streamOffset = out.size();
  out.resize(streamOffset + crypto_secretstream_xchacha20poly1305_HEADERBYTES);
  const qsizetype cipherOffset = out.size();
  out.resize(cipherOffset + plain.size() + crypto_secretstream_xchacha20poly1305_ABYTES);
  crypto_secretstream_xchacha20poly1305_state state;
  const int initRc = crypto_secretstream_xchacha20poly1305_init_push(&state, u(out) + streamOffset, cu(key));
  const int rc = crypto_secretstream_xchacha20poly1305_push(
      &state, u(out) + cipherOffset, nullptr, cu(plain), static_cast<unsigned long long>(plain.size()), cu(out),
      static_cast<unsigned long long>(streamOffset), crypto_secretstream_xchacha20poly1305_TAG_FINAL);
  sodium_memzero(&state, sizeof state);
  sodium_memzero(plain.data(), static_cast<size_t>(plain.size()));
  sodium_memzero(key.data(), static_cast<size_t>(key.size()));
  if (initRc != 0 || rc != 0) {
    out.clear();
    return fail(QStringLiteral("Could not encrypt the backup. No backup was saved."));
  }
  return true;
}

bool Backup::writeBackupBytes(const QByteArray &bytes, const QString &folder, const QDateTime &nowLocal,
                              const QString &liveDbPath, QString *writtenPath, QString *error) {
  auto fail = [&](const QString &e) {
    if (error)
      *error = e;
    return false;
  };
  if (!isBackupImage(bytes))
    return fail(QStringLiteral("The backup data is invalid or incomplete. No backup was saved."));
  const QString problem = folderProblem(folder, liveDbPath);
  if (!problem.isEmpty())
    return fail(problem);
  if (QFileInfo::exists(folder) && !QFileInfo(folder).isDir())
    return fail(QStringLiteral("The backup location %1 is not a folder. Choose another folder in Account > Settings > Backup.")
                    .arg(folder));
  errno = 0;
  if (!QDir().mkpath(folder)) {
    const int code = errno;
    if (code == ENOSPC || code == EDQUOT)
      return fail(QStringLiteral("Cannot create the backup folder %1 because the disk is full. Free some space or choose another folder.")
                      .arg(folder));
    return fail(QStringLiteral("Cannot create the backup folder %1. The folder is missing and could not be created. "
                               "Check that the drive is connected and that you have permission to write there.")
                    .arg(folder));
  }
  const QString again = folderProblem(folder, liveDbPath);
  if (!again.isEmpty())
    return fail(again);

  const QString base = QStringLiteral("zledger-%1").arg(nowLocal.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
  QString path = QDir(folder).filePath(base + QLatin1String(kSuffix));
  for (int n = 2; QFileInfo::exists(path) || QFileInfo(path).isSymLink(); ++n)
    path = QDir(folder).filePath(QStringLiteral("%1-%2%3").arg(base).arg(n).arg(QLatin1String(kSuffix)));
  QString writeError;
  QFileDevice::FileError writeCode = QFileDevice::NoError;
  int osCode = 0;
  if (!atomicWrite(path, bytes, &writeError, &writeCode, &osCode)) {
    const QFileInfo info(folder);
    QString message;
    if (writeCode == QFileDevice::PermissionsError) {
      message = QStringLiteral("The backup folder %1 is not writable. Choose another folder or change its permissions.").arg(folder);
    } else if (writeCode == QFileDevice::ResourceError || osCode == ENOSPC || osCode == EDQUOT) {
      message = QStringLiteral("The backup could not be saved because the disk is full. Free some space or choose another backup folder.");
    } else if (!info.exists() || !info.isDir()) {
      message = QStringLiteral("The backup folder %1 is missing. Check that the drive is connected or choose another folder.").arg(folder);
    } else if (!info.isWritable()) {
      message = QStringLiteral("The backup folder %1 is not writable. Choose another folder or change its permissions.").arg(folder);
    } else {
      const QStorageInfo storage(folder);
      if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < bytes.size())
        message = QStringLiteral("The backup could not be saved because the disk is full. Free some space or choose another backup folder.");
      else
        message = QStringLiteral("Could not write the backup to %1. Check that there is free disk space and that the drive is connected.").arg(folder);
    }
    if (!writeError.isEmpty())
      message += QStringLiteral("\nDetails: %1").arg(writeError);
    return fail(message);
  }
  if (writtenPath)
    *writtenPath = path;
  prune(folder, nowLocal);
  return true;
}

bool Backup::writeBackup(Database &db, const QString &folder, const QDateTime &nowLocal, const QString &appVersion,
                         QString *writtenPath, QString *error) {
  const QString problem = folderProblem(folder, db.encryptedPath());
  if (!problem.isEmpty()) {
    if (error)
      *error = problem;
    return false;
  }
  QByteArray bytes;
  if (!makeBackupBytes(db, nowLocal.toUTC(), appVersion, bytes, error))
    return false;
  return writeBackupBytes(bytes, folder, nowLocal, db.encryptedPath(), writtenPath, error);
}

Backup::Opened Backup::openBackup(const QString &path, const QString &password) {
  Opened o;
  auto fail = [&](Reason r, const QString &e) {
    o.wipe();
    o.reason = r;
    o.error = e;
    return o;
  };
  const QString damaged =
      QStringLiteral("Wrong password, or the backup file is damaged, truncated, or has been changed.");
  const QFileInfo info(path);
  if (info.isSymLink())
    return fail(Reason::IoError, QStringLiteral("The selected backup is a symbolic link. Choose the backup file itself."));
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return fail(Reason::IoError, QStringLiteral("Cannot read the backup: %1").arg(f.errorString()));
  if (f.size() > kMaxBackupBytes)
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  const QByteArray data = f.readAll();
  f.close();

  if (data.size() >= kMagicBytes && std::memcmp(data.constData(), "ZLEDGER1", kMagicBytes) == 0)
    return fail(Reason::NotEncryptedLedger,
                QStringLiteral("This is a zledger ledger file, not a backup. Choose a .zledger-backup file."));
  if (data.size() < kFixedPrefix || std::memcmp(data.constData(), kBackupMagic, kMagicBytes) != 0)
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  o.header.formatVersion = static_cast<int>(qFromBigEndian<quint32>(data.constData() + 8));
  o.header.schemaVersion = static_cast<int>(qFromBigEndian<quint32>(data.constData() + 12));
  o.header.createdUtc =
      QDateTime::fromSecsSinceEpoch(static_cast<qint64>(qFromBigEndian<quint64>(data.constData() + 16)), QTimeZone::utc());
  const int appLen = qFromBigEndian<quint16>(data.constData() + 24);
  const qsizetype appStart = kFixedPrefix;
  const qsizetype cryptoStart = appStart + appLen;
  if (data.size() < cryptoStart + kCryptoBytes + crypto_secretstream_xchacha20poly1305_ABYTES + 1)
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  o.header.appVersion = QString::fromUtf8(data.constData() + appStart, appLen);
  if (o.header.formatVersion != kFormatVersion)
    return fail(Reason::NewerSchema,
                QStringLiteral("This backup uses backup format version %1, which this zledger does not support. "
                               "Update zledger to restore it.")
                    .arg(o.header.formatVersion));
  if (qFromBigEndian<quint64>(data.constData() + cryptoStart) != kOps ||
      qFromBigEndian<quint64>(data.constData() + cryptoStart + 8) != kMem)
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  o.salt = data.mid(cryptoStart + 16, 16);
  const qsizetype streamOffset = cryptoStart + 32;
  const qsizetype cipherOffset = streamOffset + crypto_secretstream_xchacha20poly1305_HEADERBYTES;

  if (!Database::deriveKeyFor(password, o.salt, o.key))
    return fail(Reason::IoError, QStringLiteral("Could not derive the encryption key."));
  crypto_secretstream_xchacha20poly1305_state state;
  if (crypto_secretstream_xchacha20poly1305_init_pull(&state, cu(data) + streamOffset, cu(o.key)) != 0) {
    sodium_memzero(&state, sizeof state);
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  }
  const qsizetype cipherLen = data.size() - cipherOffset;
  const qsizetype plainLen = cipherLen - crypto_secretstream_xchacha20poly1305_ABYTES;
  o.plain = QByteArray(plainLen, Qt::Uninitialized);
  unsigned long long outLen = 0;
  unsigned char tag = 0;
  const int rc = crypto_secretstream_xchacha20poly1305_pull(
      &state, u(o.plain), &outLen, &tag, cu(data) + cipherOffset, static_cast<unsigned long long>(cipherLen), cu(data),
      static_cast<unsigned long long>(streamOffset));
  sodium_memzero(&state, sizeof state);
  if (rc != 0 || tag != crypto_secretstream_xchacha20poly1305_TAG_FINAL ||
      outLen != static_cast<unsigned long long>(plainLen) || !o.plain.startsWith("SQLite format 3"))
    return fail(Reason::WrongPasswordOrDamaged, damaged);
  return o;
}

bool Backup::summarize(Opened &opened, Summary *summary, QString *error, Reason *reason) {
  auto fail = [&](Reason r, const QString &e) {
    if (error)
      *error = e;
    if (reason)
      *reason = r;
    return false;
  };
  if (opened.reason != Reason::Ok || opened.plain.isEmpty())
    return fail(opened.reason, opened.error);
  Database temp;
  if (!temp.open(QStringLiteral(":memory:")))
    return fail(Reason::IoError, temp.lastError());
  if (!temp.adoptPlainImage(opened.plain))
    return fail(Reason::WrongPasswordOrDamaged, QStringLiteral("The backup does not contain a readable ledger."));
  const int schema = temp.schemaVersion();
  if (schema > Database::kSchemaVersion)
    return fail(Reason::NewerSchema,
                QStringLiteral("This backup uses ledger schema version %1, but this zledger only supports up to %2. "
                               "Update zledger to restore it.")
                    .arg(schema)
                    .arg(Database::kSchemaVersion));
  if (schema < 1)
    return fail(Reason::WrongPasswordOrDamaged, QStringLiteral("The backup does not contain a readable ledger."));
  if (!temp.migrateIfOlder())
    return fail(Reason::WrongPasswordOrDamaged, temp.lastError());

  Summary s;
  s.header = opened.header;
  s.header.schemaVersion = schema;
  s.migrated = schema < Database::kSchemaVersion;
  const auto accounts = temp.accounts();
  s.accounts = static_cast<int>(accounts.size());
  for (const auto &a : accounts)
    s.entries += temp.entryCount(a.id);
  FakeQuoteProvider offline;
  QuoteService quotes(temp, offline);
  Valuator valuator(temp, quotes);
  const zledger::Summary totals = valuator.summary();
  s.grandTotal = totals.total;
  s.incomplete = totals.incomplete;
  if (summary)
    *summary = s;
  if (reason)
    *reason = Reason::Ok;
  return true;
}

Backup::RestoreResult Backup::restore(Database &live, Opened &opened, const QString &password,
                                      const QDateTime &nowLocal) {
  RestoreResult r;
  Summary summary;
  if (!summarize(opened, &summary, &r.error))
    return r;
  if (!live.isEncrypted() || !live.isOpen()) {
    r.error = QStringLiteral("No encrypted ledger is open.");
    return r;
  }
  // Bring the image to the current schema in memory.
  QByteArray image = opened.plain;
  if (summary.migrated) {
    Database temp;
    if (!temp.open(QStringLiteral(":memory:")) || !temp.adoptPlainImage(opened.plain) || !temp.migrateIfOlder()) {
      r.error = temp.lastError();
      return r;
    }
    sodium_memzero(image.data(), static_cast<size_t>(image.size()));
    image = temp.serializePlain();
    if (image.isEmpty()) {
      r.error = QStringLiteral("Could not prepare the restored ledger.");
      return r;
    }
  }
  const QByteArray restoredFile = Database::encryptLedgerImage(image, opened.key, opened.salt);
  sodium_memzero(image.data(), static_cast<size_t>(image.size()));
  if (restoredFile.isEmpty()) {
    r.error = QStringLiteral("Could not encrypt the restored ledger.");
    return r;
  }

  // Safety copy of the current ledger, encrypted as it is on disk.
  if (!live.save(true)) {
    r.error = QStringLiteral("Could not save the current ledger before restoring: %1").arg(live.lastError());
    return r;
  }
  QFile current(live.encryptedPath());
  if (!current.open(QIODevice::ReadOnly)) {
    r.error = QStringLiteral("Could not read the current ledger to make a safety copy.");
    return r;
  }
  const QByteArray currentBytes = current.readAll();
  current.close();
  const QString base = live.encryptedPath() + QStringLiteral(".pre-restore-%1")
                                                 .arg(nowLocal.toString(QStringLiteral("yyyyMMdd-HHmmss")));
  QString safety = base + QStringLiteral(".bak");
  for (int n = 2; QFileInfo::exists(safety) || QFileInfo(safety).isSymLink(); ++n)
    safety = base + QStringLiteral("-%1.bak").arg(n);
  QString error;
  if (!atomicWrite(safety, currentBytes, &error)) {
    r.error = QStringLiteral("Could not write the safety copy before restoring: %1").arg(error);
    return r;
  }
  r.safetyCopyPath = safety;

  if (!live.replaceLiveWith(restoredFile, password)) {
    r.error = QStringLiteral("Could not restore the backup: %1 The safety copy is at %2.")
                  .arg(live.lastError(), safety);
    return r;
  }
  r.ok = true;
  return r;
}

int Backup::prune(const QString &folder, const QDateTime &nowLocal, QStringList *removed) {
  Q_UNUSED(nowLocal); // Retention counts distinct days and months that have backups.
  const QDir dir(folder);
  if (!dir.exists())
    return 0;
  struct Item {
    QString name;
    QDateTime time;
    int suffix = 1;
  };
  QVector<Item> items;
  const auto entries = dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                         QDir::Name);
  for (const QFileInfo &fi : entries) {
    if (fi.isSymLink() || !fi.isFile())
      continue;
    const QDateTime t = fileNameTime(fi.fileName());
    if (t.isValid())
      items.append({fi.fileName(), t, fileNameSuffix(fi.fileName())});
  }

  // Newest per day and per month.
  QHash<QDate, int> newestDay;
  QHash<QDate, int> newestMonth;
  auto newer = [&](int a, int b) {
    if (items[a].time != items[b].time)
      return items[a].time > items[b].time;
    if (items[a].suffix != items[b].suffix)
      return items[a].suffix > items[b].suffix;
    return items[a].name > items[b].name;
  };
  for (int i = 0; i < items.size(); ++i) {
    const QDate d = items[i].time.date();
    const QDate m(d.year(), d.month(), 1);
    if (!newestDay.contains(d) || newer(i, newestDay[d]))
      newestDay[d] = i;
    if (!newestMonth.contains(m) || newer(i, newestMonth[m]))
      newestMonth[m] = i;
  }
  // The newest backup of each of the 30 most recent distinct days that have
  // backups, plus the newest of each of the 12 most recent distinct months.
  QList<QDate> days = newestDay.keys();
  std::sort(days.begin(), days.end(), std::greater<QDate>());
  QList<QDate> months = newestMonth.keys();
  std::sort(months.begin(), months.end(), std::greater<QDate>());
  QSet<int> keep;
  for (int i = 0; i < days.size() && i < 30; ++i)
    keep.insert(newestDay[days[i]]);
  for (int i = 0; i < months.size() && i < 12; ++i)
    keep.insert(newestMonth[months[i]]);

  int count = 0;
  for (int i = 0; i < items.size(); ++i) {
    if (keep.contains(i))
      continue;
    const QString path = dir.filePath(items[i].name);
    if (QFileInfo(path).isSymLink())
      continue;
    if (QFile::remove(path)) {
      ++count;
      if (removed)
        removed->append(items[i].name);
    }
  }
  return count;
}

Backup::Platform Backup::currentPlatform() {
#ifdef Q_OS_MACOS
  return Platform::MacOS;
#else
  return Platform::Linux;
#endif
}

QString Backup::defaultFolder(const QString &home, Platform platform, QString *note) {
  if (note)
    note->clear();
  if (platform == Platform::Linux)
    return home + QStringLiteral("/Box/zledger-backups");
  const QString cloud = home + QStringLiteral("/Library/CloudStorage");
  QString box;
  if (QFileInfo(cloud + QStringLiteral("/Box-Box")).isDir()) {
    box = cloud + QStringLiteral("/Box-Box");
  } else {
    const QStringList names = QDir(cloud).entryList({QStringLiteral("Box-Box*")}, QDir::Dirs | QDir::NoDotAndDotDot,
                                                    QDir::Name);
    for (const QString &n : names) {
      if (!QFileInfo(cloud + QLatin1Char('/') + n).isSymLink()) {
        box = cloud + QLatin1Char('/') + n;
        break;
      }
    }
  }
  if (!box.isEmpty())
    return box + QStringLiteral("/zledger-backups");
  if (note)
    *note = QStringLiteral("Box Drive was not found, so backups go to this local folder and are not synced to Box. "
                           "Choose a folder in Box Drive to sync them.");
  // Tests isolate application data even on macOS, where the native location
  // does not follow HOME.
  const QString testData = qEnvironmentVariable("ZLEDGER_TEST_DATA_HOME");
  const QString data = testData.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) : testData;
  return data + QStringLiteral("/backups");
}

QString Backup::configuredFolder(Database &db, const QString &home, Platform platform, QString *note) {
  const QString saved = db.isOpen() ? db.setting(QLatin1String(kFolderSetting)).trimmed() : QString();
  if (!saved.isEmpty()) {
    if (note)
      note->clear();
    return saved;
  }
  return defaultFolder(home, platform, note);
}

QString Backup::folderProblem(const QString &folder, const QString &liveDbPath) {
  if (folder.trimmed().isEmpty())
    return QStringLiteral("Choose a backup folder.");
  if (liveDbPath.isEmpty())
    return {};
  const QString liveDir = cleanAbsolute(QFileInfo(liveDbPath).absolutePath());
  const QString target = cleanAbsolute(folder);
  if (target == liveDir)
    return QStringLiteral("The backup folder cannot be the folder that holds the live ledger.");
  if (isWithin(liveDir, target))
    return QStringLiteral("The backup folder cannot contain the folder that holds the live ledger.");
  return {};
}

bool Backup::liveDbInSyncedFolder(const QString &liveDbPath, const QString &home) {
  if (liveDbPath.isEmpty())
    return false;
  const QString live = cleanAbsolute(liveDbPath);
  const QString h = cleanAbsolute(home);
  for (const QString &root : {QStringLiteral("/Box"), QStringLiteral("/box"), QStringLiteral("/Library/CloudStorage")}) {
    if (isWithin(live, h + root) && live != h + root)
      return true;
  }
  return false;
}

QDateTime Backup::lastBackupUtc(Database &db) {
  if (!db.isOpen())
    return {};
  const QString s = db.setting(QLatin1String(kLastBackupSetting));
  if (s.isEmpty())
    return {};
  return QDateTime::fromString(s, Qt::ISODate).toUTC();
}

bool Backup::dailyBackupDue(Database &db, const QDateTime &nowUtc) {
  const QDateTime last = lastBackupUtc(db);
  return !last.isValid() || last.secsTo(nowUtc.toUTC()) >= 24 * 60 * 60;
}

QDateTime Backup::latestBackupUtcInFolder(const QString &folder) {
  QDir dir(folder);
  if (!dir.exists())
    return {};
  QDateTime newest;
  const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoSymLinks);
  for (const QFileInfo &fi : entries) {
    if (fi.isSymLink())
      continue;
    const QDateTime t = fileNameTime(fi.fileName());
    if (!t.isValid())
      continue;
    const QDateTime utc = t.toUTC();
    if (!newest.isValid() || utc > newest)
      newest = utc;
  }
  return newest;
}

bool Backup::folderDailyBackupDue(const QString &folder, const QDateTime &nowUtc) {
  const QDateTime last = latestBackupUtcInFolder(folder);
  return !last.isValid() || last.secsTo(nowUtc.toUTC()) >= 24 * 60 * 60;
}

QString Backup::passwordWarning() {
  return QStringLiteral("A backup can be opened only with the password the ledger had when the backup was made. "
                        "If that password is lost, the backup cannot be opened or recovered, and nobody can reset it.");
}

BackupScheduler::BackupScheduler(Database &db, QObject *parent) : QObject(parent), m_db(db) {
  m_timer = new QTimer(this);
  m_timer->setObjectName(QStringLiteral("dailyBackupTimer"));
  m_timer->setInterval(60 * 60 * 1000);
  connect(m_timer, &QTimer::timeout, this, [this] { runDailyIfDue(); });
}

QDateTime BackupScheduler::now() const { return m_clock ? m_clock() : QDateTime::currentDateTime(); }

QString BackupScheduler::folder(QString *note) const {
  const QString home = m_home.isEmpty() ? QDir::homePath() : m_home;
  return Backup::configuredFolder(m_db, home, Backup::currentPlatform(), note);
}

bool BackupScheduler::backUpNow(QString *writtenPath, QString *error) {
  QString path, failure;
  bool ok = false;
  if (m_remoteBackup && !m_db.isEncrypted()) {
    QByteArray bytes;
    if (m_remoteBackup(bytes, &failure, m_automatic))
      ok = Backup::writeBackupBytes(bytes, folder(), now(), m_db.encryptedPath(), &path, &failure);
  } else {
    ok = Backup::writeBackup(m_db, folder(), now(), QLatin1String(kVersionString), &path, &failure);
  }
  if (!ok) {
    if (failure.isEmpty())
      failure = QStringLiteral("Unknown error.");
    if (error)
      *error = failure;
    if (m_automatic)
      m_automaticFailure = failure;
  }
  if (ok) {
    m_automaticFailure.clear();
    ++m_written;
    m_db.setSetting(QLatin1String(Backup::kLastBackupSetting), now().toUTC().toString(Qt::ISODate));
    // Record what was backed up, so close and lock can skip when nothing changed.
    m_db.setSetting(QLatin1String(Backup::kFingerprintSetting), Backup::contentFingerprint(m_db));
    if (writtenPath)
      *writtenPath = path;
  }
  emit backupFinished(ok, ok ? QStringLiteral("Backed up to %1").arg(path)
                             : QStringLiteral("Backup failed: %1").arg(failure));
  return ok;
}

bool BackupScheduler::runAutomatic() {
  m_automatic = true;
  const bool ok = backUpNow();
  m_automatic = false;
  return ok;
}

bool BackupScheduler::runDailyIfDue() {
  if (!canBackUp())
    return false;
  if (!Backup::dailyBackupDue(m_db, now()))
    return false;
  return runAutomatic();
}

bool BackupScheduler::backupBeforeClose() {
  if (!canBackUp())
    return false;
  if (!Backup::changedSinceLastBackup(m_db))
    return false;
  return runAutomatic();
}

void BackupScheduler::start() {
  runDailyIfDue();
  m_timer->start();
}

} // namespace zledger
