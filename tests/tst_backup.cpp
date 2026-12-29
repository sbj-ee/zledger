#include "Auth.hpp"
#include "Backup.hpp"
#include "Database.hpp"

#include <QDir>
#include <QFile>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic test password");
const QString kOldPassword = QStringLiteral("synthetic earlier password");
const QByteArray kMarker("SYNTHETIC-BACKUP-MARKER-ACME");

QByteArray readAll(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
void writeAll(const QString &path, const QByteArray &data) {
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
  QCOMPARE(f.write(data), data.size());
}

void create(Database &db, const QString &path, const QString &password = kPassword) {
  db.attachEncryptedPath(path);
  AuthManager auth(db);
  QVERIFY(auth.setUp(password));
  QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
}

void fill(Database &db) {
  Account a;
  a.name = QStringLiteral("Sample Checking");
  a.type = AccountType::Bank;
  a.startingBalance = 100000;
  a.openingDate = QDate(2026, 12, 31);
  const auto id = db.addAccount(a);
  QVERIFY(id.has_value());
  BankEntry e;
  e.accountId = *id;
  e.date = QDate(2027, 1, 2);
  e.description = QString::fromLatin1(kMarker);
  e.amount = -2550;
  QVERIFY(db.addBankEntry(e).has_value());
  Account b;
  b.name = QStringLiteral("Sample Brokerage");
  b.type = AccountType::Brokerage;
  b.startingBalance = 50000;
  b.openingDate = QDate(2026, 12, 31);
  QVERIFY(db.addAccount(b).has_value());
}

QString dump(Database &db) {
  QString out;
  for (const auto &a : db.accounts()) {
    out += QStringLiteral("%1|%2|%3|%4|%5\n").arg(a.id).arg(a.name).arg(a.startingBalance).arg(a.sortOrder)
               .arg(a.openingDate.toString(Qt::ISODate));
    for (const auto &e : db.bankEntries(a.id))
      out += QStringLiteral("  b %1|%2|%3|%4\n").arg(e.id).arg(e.date.toString(Qt::ISODate)).arg(e.description).arg(e.amount);
    for (const auto &e : db.brokerageEntries(a.id))
      out += QStringLiteral("  k %1|%2|%3\n").arg(e.id).arg(e.date.toString(Qt::ISODate)).arg(e.symbol);
  }
  return out;
}

QDateTime local(int y, int m, int d, int hh = 12, int mm = 0, int ss = 0) {
  return QDateTime(QDate(y, m, d), QTime(hh, mm, ss), QTimeZone::systemTimeZone());
}

void touch(const QString &path) {
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly));
  f.write("x");
}
} // namespace

class TstBackup : public QObject {
  Q_OBJECT
private slots:
  void roundTripIdenticalData() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    fill(db);
    const QString before = dump(db);
    const QString folder = dir.filePath("backups");
    QString written, error;
    QVERIFY2(Backup::writeBackup(db, folder, local(2027, 1, 5, 8, 30, 0), QStringLiteral("0.4.0"), &written, &error),
             qPrintable(error));
    QCOMPARE(QFileInfo(written).fileName(), QStringLiteral("zledger-20270105-083000-000.zledger-backup"));
    const QByteArray bytes = readAll(written);
    QVERIFY(bytes.startsWith("ZLBACK01"));
    QVERIFY(!bytes.contains(kMarker));
    QVERIFY(!bytes.contains("SQLite format 3"));
    QVERIFY(!bytes.contains("CREATE TABLE"));

    auto opened = Backup::openBackup(written, kPassword);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    QCOMPARE(opened.header.formatVersion, 1);
    QCOMPARE(opened.header.schemaVersion, Database::kSchemaVersion);
    QCOMPARE(opened.header.appVersion, QStringLiteral("0.4.0"));
    QCOMPARE(opened.header.createdUtc, local(2027, 1, 5, 8, 30, 0).toUTC());
    Backup::Summary s;
    QVERIFY(Backup::summarize(opened, &s, &error));
    QCOMPARE(s.accounts, 2);
    QCOMPARE(s.entries, 1);
    QCOMPARE(s.grandTotal, Cents(100000 - 2550 + 50000));

    // Change the ledger, then restore.
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2027, 1, 3);
    e.amount = 100;
    QVERIFY(db.addBankEntry(e).has_value());
    QVERIFY(dump(db) != before);
    const auto r = Backup::restore(db, opened, kPassword, local(2027, 1, 6));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(dump(db), before);
    QVERIFY(db.isEncrypted());
    opened.wipe();

    // Reopen from disk with the backup's password.
    db.close();
    Database again;
    again.attachEncryptedPath(path);
    QVERIFY(again.unlockEncrypted(path, kPassword));
    QCOMPARE(dump(again), before);
  }

  void snapshotIsConsistent() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    fill(db);
    QByteArray snap;
    QVERIFY(db.snapshotPlain(snap));
    QVERIFY(snap.startsWith("SQLite format 3"));
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2027, 1, 4);
    e.amount = 999;
    QVERIFY(db.addBankEntry(e).has_value());
    QByteArray later;
    QVERIFY(db.snapshotPlain(later));
    QVERIFY(snap != later);
    Database copy;
    QVERIFY(copy.open(QStringLiteral(":memory:")));
    QVERIFY(copy.adoptPlainImage(snap));
    QCOMPARE(copy.entryCount(copy.accounts().first().id), 1);
    // The snapshot is a standalone database image that passes SQLite's own check.
    QSqlQuery q(copy.db());
    QVERIFY(q.exec(QStringLiteral("PRAGMA integrity_check")));
    QVERIFY(q.next());
    QCOMPARE(q.value(0).toString(), QStringLiteral("ok"));
  }

  void atomicWriteLeavesNoTempFiles() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    fill(db);
    const QString folder = dir.filePath("backups");
    QString written;
    QVERIFY(Backup::writeBackup(db, folder, local(2027, 1, 5, 8, 0, 0), QStringLiteral("0.4.0"), &written));
    // Same second: a numbered name, never an overwrite.
    QString second;
    QVERIFY(Backup::writeBackup(db, folder, local(2027, 1, 5, 8, 0, 0), QStringLiteral("0.4.0"), &second));
    QVERIFY(written != second);
    QCOMPARE(QFileInfo(written).fileName(), QStringLiteral("zledger-20270105-080000-000.zledger-backup"));
    QCOMPARE(QFileInfo(second).fileName(), QStringLiteral("zledger-20270105-080000-000-2.zledger-backup"));
    const QStringList names = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    // Retention keeps only the newest backup of that day: the -2 collision copy.
    QCOMPARE(names, QStringList{QStringLiteral("zledger-20270105-080000-000-2.zledger-backup")});
    // A later millisecond sorts after, even without a suffix.
    QString third;
    QDateTime later = local(2027, 1, 5, 8, 0, 0).addMSecs(5);
    QVERIFY(Backup::writeBackup(db, folder, later, QStringLiteral("0.4.0"), &third));
    QCOMPARE(QFileInfo(third).fileName(), QStringLiteral("zledger-20270105-080000-005.zledger-backup"));
    QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
             QStringList{QStringLiteral("zledger-20270105-080000-005.zledger-backup")});
    // Folder that cannot be created: a file in the way.
    const QString blocker = dir.filePath("blocker");
    touch(blocker);
    QString error;
    QVERIFY(!Backup::writeBackup(db, blocker + QStringLiteral("/backups"), local(2027, 1, 5), QStringLiteral("0.4.0"),
                                 nullptr, &error));
    QVERIFY(!error.isEmpty());
  }

  void wrongPasswordFailsCleanly() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    fill(db);
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("0.4.0"), &written));
    auto opened = Backup::openBackup(written, QStringLiteral("not the password"));
    QCOMPARE(opened.reason, Backup::Reason::WrongPasswordOrDamaged);
    QVERIFY(opened.plain.isEmpty());
    QVERIFY(opened.error.contains(QStringLiteral("Wrong password")));
  }

  void corruptAndTruncatedFailCleanly() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    fill(db);
    const QString before = dump(db);
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("0.4.0"), &written));
    const QByteArray good = readAll(written);

    const QString truncated = dir.filePath("truncated.zledger-backup");
    writeAll(truncated, good.left(good.size() / 2));
    auto t = Backup::openBackup(truncated, kPassword);
    QVERIFY(t.reason != Backup::Reason::Ok);

    QByteArray flipped = good;
    flipped[flipped.size() - 5] = static_cast<char>(flipped[flipped.size() - 5] ^ 0x40);
    const QString corrupt = dir.filePath("corrupt.zledger-backup");
    writeAll(corrupt, flipped);
    auto c = Backup::openBackup(corrupt, kPassword);
    QCOMPARE(c.reason, Backup::Reason::WrongPasswordOrDamaged);

    QByteArray headerChanged = good;
    headerChanged[15] = static_cast<char>(headerChanged[15] ^ 0x01); // schema version byte, authenticated
    const QString hc = dir.filePath("header.zledger-backup");
    writeAll(hc, headerChanged);
    QVERIFY(Backup::openBackup(hc, kPassword).reason != Backup::Reason::Ok);

    const QString empty = dir.filePath("empty.zledger-backup");
    writeAll(empty, QByteArray());
    QVERIFY(Backup::openBackup(empty, kPassword).reason != Backup::Reason::Ok);

    // The live ledger file is not a backup.
    QVERIFY(db.save(true));
    auto live = Backup::openBackup(path, kPassword);
    QCOMPARE(live.reason, Backup::Reason::NotEncryptedLedger);
    QCOMPARE(dump(db), before);
  }

  void newerSchemaRejected() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    fill(db);
    {
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 99")));
    }
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("9.0.0"), &written));
    auto opened = Backup::openBackup(written, kPassword);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    QString error;
    Backup::Reason reason = Backup::Reason::Ok;
    QVERIFY(!Backup::summarize(opened, nullptr, &error, &reason));
    QCOMPARE(reason, Backup::Reason::NewerSchema);
    QVERIFY(error.contains(QStringLiteral("newer")) || error.contains(QStringLiteral("schema version 99")));
    opened.wipe();
  }

  void olderSchemaMigrated() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    fill(db);
    {
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("ALTER TABLE accounts DROP COLUMN opening_date")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 1")));
    }
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("0.3.0"), &written));
    auto opened = Backup::openBackup(written, kPassword);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    Backup::Summary s;
    QString error;
    QVERIFY2(Backup::summarize(opened, &s, &error), qPrintable(error));
    QCOMPARE(s.header.schemaVersion, 1);
    QVERIFY(s.migrated);
    QCOMPARE(s.accounts, 2);
    const auto r = Backup::restore(db, opened, kPassword, local(2027, 1, 6));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
    for (const auto &a : db.accounts())
      QVERIFY(a.openingDate.isValid());
    opened.wipe();
  }

  void safetyCopyWrittenBeforeRestore() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    fill(db);
    const QString original = dump(db);
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("0.4.0"), &written));
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2027, 1, 3);
    e.amount = 4200;
    QVERIFY(db.addBankEntry(e).has_value());
    const QString changed = dump(db);
    auto opened = Backup::openBackup(written, kPassword);
    const auto r = Backup::restore(db, opened, kPassword, local(2027, 1, 6, 9, 0, 0));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(QFileInfo(r.safetyCopyPath).fileName(), QStringLiteral("ledger.sqlite.pre-restore-20270106-090000.bak"));
    QCOMPARE(QFileInfo(r.safetyCopyPath).absolutePath(), QFileInfo(path).absolutePath());
    const QByteArray safety = readAll(r.safetyCopyPath);
    QVERIFY(safety.startsWith("ZLEDGER1"));
    QVERIFY(!safety.contains("SQLite format 3"));
    QCOMPARE(dump(db), original);

    // The safety copy opens with the current password and holds the pre-restore ledger.
    db.close();
    Database check;
    check.attachEncryptedPath(r.safetyCopyPath);
    QVERIFY(check.unlockEncrypted(r.safetyCopyPath, kPassword));
    QCOMPARE(dump(check), changed);
    opened.wipe();
  }

  void restoreWithDifferentPassword() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path, kOldPassword);
    fill(db);
    const QString original = dump(db);
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("b"), local(2027, 1, 5), QStringLiteral("0.4.0"), &written));
    db.close();

    Database current;
    create(current, dir.filePath("other.sqlite"), kPassword);
    // Use a separate live ledger opened with the current password.
    const QString live = dir.filePath("other.sqlite");
    BankEntry e;
    Q_UNUSED(e);
    auto opened = Backup::openBackup(written, kOldPassword);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    const auto r = Backup::restore(current, opened, kOldPassword, local(2027, 1, 6));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(dump(current), original);
    current.close();
    Database reopened;
    reopened.attachEncryptedPath(live);
    QVERIFY(!reopened.unlockEncrypted(live, kPassword));
    reopened.close();
    QVERIFY(reopened.unlockEncrypted(live, kOldPassword));
    opened.wipe();
  }

  void retentionKeepsDailyAndMonthly() {
    QTemporaryDir dir;
    const QString folder = dir.filePath("b");
    QVERIFY(QDir().mkpath(folder));
    const QDateTime now = local(2027, 6, 15, 18, 0, 0);
    auto name = [](QDate d, QTime t, const QString &suffix = QString()) {
      return Backup::fileName(QDateTime(d, t, QTimeZone::systemTimeZone())) .replace(QStringLiteral(".zledger-backup"), suffix + QStringLiteral(".zledger-backup"));
    };
    // Two backups on each day for 500 days back, plus a same-millisecond
    // collision copy (-2) of the 20:00 backup on three days.
    for (int d = 0; d < 500; ++d) {
      const QDate day = now.date().addDays(-d);
      touch(QDir(folder).filePath(name(day, QTime(8, 0))));
      touch(QDir(folder).filePath(name(day, QTime(20, 0))));
      if (d == 0 || d == 3 || d == 40)
        touch(QDir(folder).filePath(name(day, QTime(20, 0), QStringLiteral("-2"))));
    }
    // Days with gaps: a second folder where backups exist only every 3 days.
    const QString gaps = dir.filePath("gaps");
    QVERIFY(QDir().mkpath(gaps));
    for (int d = 0; d < 300; d += 3)
      touch(QDir(gaps).filePath(name(now.date().addDays(-d), QTime(7, 0))));

    // Unrelated files and a symlink that looks like a backup.
    touch(QDir(folder).filePath(QStringLiteral("notes.txt")));
    touch(QDir(folder).filePath(QStringLiteral("zledger-20200101-000000-000.zledger-backup.txt")));
    touch(QDir(folder).filePath(QStringLiteral("zledger-20200101-000000.zledger-backup")));
    touch(QDir(folder).filePath(QStringLiteral("zledger-2020-01-01.zledger-backup")));
    const QString outside = dir.filePath("outside.txt");
    touch(outside);
    const QString link = QDir(folder).filePath(QStringLiteral("zledger-20200102-000000-000.zledger-backup"));
    QVERIFY(QFile::link(outside, link));
    const QString dirLink = QDir(folder).filePath(QStringLiteral("zledger-20200103-000000-000.zledger-backup"));
    QVERIFY(QFile::link(dir.path(), dirLink));

    Backup::prune(folder, now);

    // Expected, written out explicitly. Daily: the newest backup (20:00, and
    // its -2 collision copy when present) of each day from 2027-06-15 back to
    // 2027-05-17 (30 days). Monthly: the newest backup of each month from
    // June 2027 back to July 2026 (12 months). May 31 and June 15 are in both.
    QStringList expected;
    for (int d = 0; d < 30; ++d) {
      const QDate day = QDate(2027, 6, 15).addDays(-d);
      expected << name(day, QTime(20, 0), (d == 0 || d == 3) ? QStringLiteral("-2") : QString());
    }
    const QList<QDate> monthEnds = {QDate(2027, 4, 30), QDate(2027, 3, 31), QDate(2027, 2, 28), QDate(2027, 1, 31),
                                    QDate(2026, 12, 31), QDate(2026, 11, 30), QDate(2026, 10, 31), QDate(2026, 9, 30),
                                    QDate(2026, 8, 31), QDate(2026, 7, 31)};
    for (const QDate &d : monthEnds)
      expected << name(d, QTime(20, 0));
    expected.sort();

    QStringList kept;
    for (const QFileInfo &fi : QDir(folder).entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot))
      if (Backup::isBackupFileName(fi.fileName()) && !fi.isSymLink())
        kept << fi.fileName();
    kept.sort();
    QCOMPARE(kept, expected);
    QCOMPARE(kept.size(), 40);

    // Gaps: 30 distinct days reach back 87 days; monthly adds month-end-ish
    // copies older than that, one per month, for 12 distinct months.
    Backup::prune(gaps, now);
    QStringList keptGaps = QDir(gaps).entryList(QDir::Files);
    keptGaps.sort();
    QStringList expectedGaps;
    QSet<QString> monthsSeen;
    int daysSeen = 0;
    for (int d = 0; d < 300; d += 3) {
      const QDate day = QDate(2027, 6, 15).addDays(-d);
      const QString month = day.toString(QStringLiteral("yyyy-MM"));
      bool keep = false;
      if (daysSeen < 30) {
        keep = true;
        ++daysSeen;
      }
      if (!monthsSeen.contains(month)) {
        if (monthsSeen.size() < 12)
          keep = true;
        monthsSeen.insert(month);
      }
      if (keep)
        expectedGaps << name(day, QTime(7, 0));
    }
    expectedGaps.sort();
    QCOMPARE(keptGaps, expectedGaps);

    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("notes.txt"))));
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("zledger-20200101-000000-000.zledger-backup.txt"))));
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("zledger-20200101-000000.zledger-backup"))));
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("zledger-2020-01-01.zledger-backup"))));
    QVERIFY(QFileInfo(link).isSymLink());
    QVERIFY(QFileInfo(dirLink).isSymLink());
    QVERIFY(QFileInfo::exists(outside));
  }

  void liveDbFolderGuard() {
    QTemporaryDir dir;
    const QString liveDir = dir.filePath("data/zledger");
    QVERIFY(QDir().mkpath(liveDir));
    const QString live = liveDir + QStringLiteral("/zledger.sqlite");
    touch(live);
    QVERIFY(!Backup::folderProblem(liveDir, live).isEmpty());
    QVERIFY(!Backup::folderProblem(dir.filePath("data"), live).isEmpty());
    QVERIFY(!Backup::folderProblem(dir.path(), live).isEmpty());
    QVERIFY(!Backup::folderProblem(QString(), live).isEmpty());
    QVERIFY(Backup::folderProblem(dir.filePath("backups"), live).isEmpty());
    QVERIFY(Backup::folderProblem(liveDir + QStringLiteral("/backups"), live).isEmpty());
    // Symlink to the live folder is refused too.
    const QString link = dir.filePath("link");
    QVERIFY(QFile::link(liveDir, link));
    QVERIFY(!Backup::folderProblem(link, live).isEmpty());

    Database db;
    create(db, live + QStringLiteral(".enc"));
    QString error;
    QVERIFY(!Backup::writeBackup(db, liveDir, local(2027, 1, 5), QStringLiteral("0.4.0"), nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("live ledger")));

    const QString home = dir.filePath("home");
    QVERIFY(Backup::liveDbInSyncedFolder(home + "/Box/zledger/zledger.sqlite", home));
    QVERIFY(Backup::liveDbInSyncedFolder(home + "/Library/CloudStorage/Box-Box/zledger.sqlite", home));
    QVERIFY(!Backup::liveDbInSyncedFolder(home + "/.local/share/zledger/zledger.sqlite", home));
  }

  void defaultFolders() {
    QTemporaryDir dir;
    const QString home = dir.path();
    QString note;
    QCOMPARE(Backup::defaultFolder(home, Backup::Platform::Linux, &note), home + "/Box/zledger-backups");
    QVERIFY(note.isEmpty());
    const QString macFallback = Backup::defaultFolder(home, Backup::Platform::MacOS, &note);
    QVERIFY(!note.isEmpty());
    QVERIFY(note.contains(QStringLiteral("Box Drive was not found")));
    QVERIFY(macFallback.endsWith(QStringLiteral("/backups")));
    QVERIFY(!macFallback.startsWith(home + "/Library"));
    QVERIFY(QDir().mkpath(home + "/Library/CloudStorage/Box-Box"));
    QCOMPARE(Backup::defaultFolder(home, Backup::Platform::MacOS, &note),
             home + "/Library/CloudStorage/Box-Box/zledger-backups");
    QVERIFY(note.isEmpty());
  }

  void scheduleDailyAndOnClose() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    fill(db);
    const QString home = dir.filePath("home");
    QString expectedFolder = home + "/Box/zledger-backups";
#ifdef Q_OS_MACOS
    QVERIFY(QDir().mkpath(home + "/Library/CloudStorage/Box-Box"));
    expectedFolder = home + "/Library/CloudStorage/Box-Box/zledger-backups";
#endif
    BackupScheduler scheduler(db);
    scheduler.setHomeForTests(home);
    QDateTime clock = local(2027, 1, 5, 9, 0, 0);
    scheduler.setClockForTests([&] { return clock; });
    QCOMPARE(scheduler.folder(), expectedFolder);

    QVERIFY(scheduler.runDailyIfDue()); // never backed up
    QCOMPARE(scheduler.backupsWritten(), 1);
    clock = clock.addSecs(60 * 60);
    QVERIFY(!scheduler.runDailyIfDue());
    QCOMPARE(scheduler.backupsWritten(), 1);
    clock = clock.addSecs(23 * 60 * 60 + 1);
    QVERIFY(scheduler.runDailyIfDue());
    QCOMPARE(scheduler.backupsWritten(), 2);
    QVERIFY(Backup::lastBackupUtc(db).isValid());

    // Nothing changed since the last backup: close skips quietly.
    clock = clock.addSecs(5 * 60);
    QVERIFY(!scheduler.backupBeforeClose());
    QCOMPARE(scheduler.backupsWritten(), 2);
    // A changed ledger is backed up on close.
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2027, 1, 3);
    e.amount = 700;
    QVERIFY(db.addBankEntry(e).has_value());
    QVERIFY(scheduler.backupBeforeClose());
    QCOMPARE(scheduler.backupsWritten(), 3);
    QVERIFY(!scheduler.backupBeforeClose());
    // Changing only a setting counts as a change.
    QVERIFY(db.setSetting(QStringLiteral("idle_lock_minutes"), QStringLiteral("30")));
    QVERIFY(Backup::changedSinceLastBackup(db));
    // Back Up Now always writes, even when nothing changed.
    QVERIFY(scheduler.backUpNow());
    QVERIFY(!Backup::changedSinceLastBackup(db));
    QVERIFY(scheduler.backUpNow());
    QCOMPARE(scheduler.backupsWritten(), 5);
    // Retention keeps only the newest backup of each recent day.
    const QStringList files = QDir(expectedFolder).entryList(QDir::Files);
    QCOMPARE(files.size(), 2);

    // Locked ledger: nothing is written.
    db.close();
    QVERIFY(!scheduler.backupBeforeClose());
    QVERIFY(!scheduler.runDailyIfDue());
    QCOMPARE(scheduler.backupsWritten(), 5);
  }

  void fingerprintSurvivesReopenAndIgnoresBackupRecord() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    QString fingerprint;
    {
      Database db;
      create(db, path);
      fill(db);
      BackupScheduler scheduler(db);
      scheduler.setHomeForTests(dir.filePath("home"));
      QVERIFY(Backup::changedSinceLastBackup(db));
      QVERIFY(scheduler.backUpNow());
      QVERIFY(!Backup::changedSinceLastBackup(db));
      fingerprint = Backup::contentFingerprint(db);
      db.close();
    }
    Database db;
    db.attachEncryptedPath(path);
    QVERIFY(db.unlockEncrypted(path, kPassword));
    QCOMPARE(Backup::contentFingerprint(db), fingerprint);
    QVERIFY(!Backup::changedSinceLastBackup(db));
    BackupScheduler scheduler(db);
    scheduler.setHomeForTests(dir.filePath("home"));
    QVERIFY(!scheduler.backupBeforeClose());
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2027, 1, 4);
    e.amount = 100;
    const auto id = db.addBankEntry(e);
    QVERIFY(id.has_value());
    QVERIFY(Backup::changedSinceLastBackup(db));
    // Undoing the change by hand makes the content identical again.
    QVERIFY(db.deleteBankEntry(*id));
    QVERIFY(!Backup::changedSinceLastBackup(db));
  }
};

QTEST_GUILESS_MAIN(TstBackup)
#include "tst_backup.moc"
