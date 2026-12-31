#include "Auth.hpp"
#include "Database.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlQuery>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
// Synthetic test data only.
const QString kPassword = QStringLiteral("synthetic test password");
const QString kNewPassword = QStringLiteral("synthetic replacement password");
const QByteArray kMarker("SYNTHETIC-ACCOUNT-MARKER-ACME");

QByteArray readAll(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void writeAll(const QString &path, const QByteArray &data) {
  QFile f(path);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
  QCOMPARE(f.write(data), data.size());
}

void create(Database &db, const QString &path) {
  db.attachEncryptedPath(path);
  AuthManager auth(db);
  QVERIFY(auth.setUp(kPassword));
  QCOMPARE(auth.signIn(kPassword, QString(), 1000), SignInResult::Ok);
}

void checkNoPlaintext(const QString &dir) {
  const QDir d(dir);
  const QStringList files = d.entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
  QVERIFY(!files.isEmpty());
  for (const QString &name : files) {
    const QByteArray data = readAll(d.filePath(name));
    QVERIFY2(!data.contains(kMarker), qPrintable(name));
    QVERIFY2(!data.contains("SQLite format 3"), qPrintable(name));
    QVERIFY2(!data.contains("$argon2id$"), qPrintable(name));
    QVERIFY2(!data.contains(kPassword.toUtf8()), qPrintable(name));
    QVERIFY2(!data.contains("CREATE TABLE"), qPrintable(name));
    QVERIFY2(!data.contains(QStringLiteral("synthetic note").toUtf8()), qPrintable(name));
  }
}
}

class TstEncryption : public QObject {
  Q_OBJECT
private slots:
  void roundTrip() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    {
      Database db;
      create(db, path);
      QVERIFY(db.isEncrypted());
      QCOMPARE(db.db().databaseName(), QStringLiteral(":memory:"));
      const auto id = db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 12345, 0, QDate(2000, 1, 1)});
      QVERIFY(id);
      BankEntry e;
      e.accountId = *id;
      e.date = QDate(2026, 3, 2);
      e.amount = -100;
      e.notes = QStringLiteral("synthetic note");
      QVERIFY(db.addBankEntry(e));
      QVERIFY(db.save(true));
      QVERIFY(db.setSetting("quote_refresh_minutes", "30"));
      db.close();
      QVERIFY(!db.isOpen());
      QVERIFY(!db.isEncrypted());
    }
    Database db;
    db.attachEncryptedPath(path);
    QVERIFY(!db.isOpen());
    QCOMPARE(db.schemaVersion(), -1);
    AuthManager auth(db);
    QCOMPARE(auth.signIn(kPassword, QString(), 1001), SignInResult::Ok);
    QCOMPARE(db.accounts().size(), 1);
    QCOMPARE(db.accounts().first().name, QString::fromLatin1(kMarker));
    QCOMPARE(db.accounts().first().startingBalance, 12345);
    QCOMPARE(db.bankEntries(db.accounts().first().id).first().amount, -100);
    QCOMPARE(db.setting("quote_refresh_minutes"), QStringLiteral("30"));
    // Two saves use fresh stream headers.
    const QByteArray first = readAll(path);
    QVERIFY(db.save(true));
    QVERIFY(readAll(path) != first);
  }

  void wrongPasswordLeavesFileAndDatabaseUntouched() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    db.close();
    const QByteArray before = readAll(path);
    AuthManager auth(db);
    QCOMPARE(auth.signIn(QStringLiteral("incorrect password"), QString(), 1001), SignInResult::WrongPassword);
    QVERIFY(!db.isOpen());
    QVERIFY(db.accounts().isEmpty());
    QCOMPARE(readAll(path), before);
    QCOMPARE(auth.failedAttempts(), 1);
    // An existing ledger is never overwritten by first-run creation.
    QVERIFY(!db.createEncrypted(path, kNewPassword));
    QCOMPARE(readAll(path), before);
    QCOMPARE(auth.signIn(kPassword, QString(), 1002), SignInResult::Ok);
  }

  void tamperDetection_data() {
    QTest::addColumn<int>("where");
    QTest::newRow("magic") << 0;
    QTest::newRow("parameters") << 10;
    QTest::newRow("salt") << 26;
    QTest::newRow("stream header") << 45;
    QTest::newRow("ciphertext") << 100;
    QTest::newRow("authentication tag") << -1;
    QTest::newRow("truncated") << -2;
    QTest::newRow("appended") << -3;
  }

  void tamperDetection() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    db.close();
    QByteArray data = readAll(path);
    QFETCH(int, where);
    if (where == -1)
      data[data.size() - 1] = static_cast<char>(data.at(data.size() - 1) ^ 1);
    else if (where == -2)
      data.chop(10);
    else if (where == -3)
      data.append('x');
    else
      data[where] = static_cast<char>(data.at(where) ^ 1);
    writeAll(path, data);
    QVERIFY(!db.unlockEncrypted(path, kPassword));
    QVERIFY(!db.isOpen());
    QVERIFY(!db.lastError().isEmpty());
    QCOMPARE(readAll(path), data); // damaged file is not overwritten
  }

  void noPlaintextOnDisk() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    QVERIFY(db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 500, 0, QDate(2000, 1, 1)}));
    BankEntry e;
    e.accountId = db.accounts().first().id;
    e.date = QDate(2026, 3, 2);
    e.notes = QStringLiteral("synthetic note");
    QVERIFY(db.addBankEntry(e));
    checkNoPlaintext(dir.path());
    QVERIFY(db.save(true));
    checkNoPlaintext(dir.path());
    db.close();
    checkNoPlaintext(dir.path());
    QCOMPARE(QFile::permissions(path) & (QFileDevice::ReadGroup | QFileDevice::ReadOther |
                                         QFileDevice::WriteGroup | QFileDevice::WriteOther),
             QFileDevice::Permissions());
    Database other;
    QVERIFY(!other.open(dir.filePath("plain.sqlite")));
    QVERIFY(!QFile::exists(dir.filePath("plain.sqlite")));
  }

  void passwordChangeReencrypts() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    QVERIFY(db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 500, 0, QDate(2000, 1, 1)}));
    const QByteArray before = readAll(path);
    AuthManager auth(db);
    QVERIFY(!auth.changePassword(QStringLiteral("incorrect password"), kNewPassword, 1001));
    QCOMPARE(readAll(path).size() > 0, true);
    QString error;
    QVERIFY2(auth.changePassword(kPassword, kNewPassword, 1001, &error), qPrintable(error));
    QVERIFY(readAll(path).mid(24, 16) != before.mid(24, 16)); // new salt
    db.close();
    QVERIFY(!db.unlockEncrypted(path, kPassword));
    QVERIFY(db.unlockEncrypted(path, kNewPassword));
    QCOMPARE(db.accounts().first().name, QString::fromLatin1(kMarker));
    db.close();
    QCOMPARE(auth.signIn(kNewPassword, QString(), 1002), SignInResult::Ok);
  }

  void totpDoesNotUnlockEncryptedLedger() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    AuthManager auth(db);
    const QByteArray secret("12345678901234567890");
    qint64 now = 1234567890;
    QVERIFY(auth.enableTotp(secret, Totp::formatCode(Totp::code(secret, now)), now));
    db.close();
    now += 60;
    const QString code = Totp::formatCode(Totp::code(secret, now));
    QCOMPARE(auth.signIn(code, code, now), SignInResult::WrongPassword);
    QVERIFY(!db.isOpen());
    QCOMPARE(auth.signIn(kPassword, QString(), now), SignInResult::TotpRequired);
    QCOMPARE(auth.signIn(kPassword, QStringLiteral("000000"), now), SignInResult::WrongTotp);
    QVERIFY(!db.isOpen());
    QCOMPARE(auth.signIn(kPassword, code, now), SignInResult::Ok);
    QVERIFY(db.isOpen());
  }

  void secondInstanceIsRejected() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    create(db, path);
    Database other;
    QVERIFY(!other.unlockEncrypted(path, kPassword));
    QVERIFY(!other.isOpen());
    QVERIFY(db.isOpen());
  }

  void editsPersistEncrypted() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 accountId = 0;
    {
      Database db;
      create(db, path);
      const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 1000, 0, QDate(2000, 1, 1)});
      QVERIFY(id);
      accountId = *id;
      BankEntry e;
      e.accountId = accountId;
      e.date = QDate(2026, 5, 1);
      e.description = QStringLiteral("SYNTHETIC-ACCOUNT-MARKER-ACME");
      e.amount = 250;
      const auto entryId = db.addBankEntry(e);
      QVERIFY(entryId);
      e.id = *entryId;
      e.amount = 400;
      e.cleared = true;
      QVERIFY(db.updateBankEntry(e));
      QVERIFY(db.setBankEntryFlags(*entryId, true, true));
      Account a = *db.account(accountId);
      a.name = QStringLiteral("Sample Checking Edited");
      QVERIFY(db.updateAccount(a));
      db.close();
    }
    checkNoPlaintext(dir.path());
    Database db;
    QVERIFY(db.unlockEncrypted(path, kPassword));
    QCOMPARE(db.account(accountId)->name, QStringLiteral("Sample Checking Edited"));
    const auto rows = db.bankEntries(accountId);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().amount, 400);
    QVERIFY(rows.first().cleared);
    QVERIFY(rows.first().reconciled);
  }
  void openingDateMigrationKeepsEncryptedBackup() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 bank = 0, broker = 0, empty = 0, later = 0;
    const QDate created(2026, 6, 15);
    {
      Database db;
      create(db, path);
      bank = *db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 10000, 0, QDate()});
      broker = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 20000, 1, QDate()});
      empty = *db.addAccount({0, QStringLiteral("Empty Account"), AccountType::Bank, 30000, 2, QDate()});
      later = *db.addAccount({0, QStringLiteral("Later Entries"), AccountType::Brokerage, 40000, 3, QDate()});
      auto addBank = [&](qint64 id, QDate date, Cents amount) {
        BankEntry e;
        e.accountId = id;
        e.date = date;
        e.amount = amount;
        return db.addBankEntry(e).has_value();
      };
      QVERIFY(addBank(bank, QDate(2026, 7, 1), 100));
      QVERIFY(addBank(bank, QDate(2026, 2, 3), 200));
      auto addBroker = [&](qint64 id, QDate date) {
        BrokerageEntry e;
        e.accountId = id;
        e.date = date;
        e.type = QStringLiteral("buy");
        e.symbol = QStringLiteral("ACME");
        e.shares = kSharesScale;
        e.costBasis = 1000;
        return db.addBrokerageEntry(e).has_value();
      };
      QVERIFY(addBroker(broker, QDate(2026, 4, 5)));
      QVERIFY(addBroker(later, QDate(2026, 9, 1)));

      QSqlQuery q(db.db());
      q.prepare(QStringLiteral("UPDATE accounts SET created_at = ?"));
      q.addBindValue(QDateTime(created, QTime(12, 0)).toSecsSinceEpoch());
      QVERIFY(q.exec());
      QVERIFY(q.exec(QStringLiteral("ALTER TABLE accounts DROP COLUMN opening_date")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 1")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    }
    const QByteArray original = readAll(path);
    const QString backup = path + QStringLiteral(".pre-schema-1.bak");
    QVERIFY(!QFile::exists(backup));

    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(readAll(backup), original);
      QCOMPARE(db.account(bank)->openingDate, QDate(2026, 2, 3));
      QCOMPARE(db.account(broker)->openingDate, QDate(2026, 4, 5));
      QCOMPARE(db.account(empty)->openingDate, created);
      QCOMPARE(db.account(later)->openingDate, created);

      // The user can change the migrated date; reopening must not reset it.
      Account a = *db.account(empty);
      a.openingDate = QDate(2026, 1, 10);
      QVERIFY(db.updateAccount(a));
      db.close();
    }
    checkNoPlaintext(dir.path());
    {
      Database db;
      QVERIFY(db.unlockEncrypted(path, kPassword));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(db.account(bank)->openingDate, QDate(2026, 2, 3));
      QCOMPARE(db.account(empty)->openingDate, QDate(2026, 1, 10));
      QCOMPARE(readAll(backup), original);
      QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files).size(), 1);

      // Reapplying the migration to a database that already has the column
      // keeps every assigned date.
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 1")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    }
    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(db.account(bank)->openingDate, QDate(2026, 2, 3));
      QCOMPARE(db.account(empty)->openingDate, QDate(2026, 1, 10));
      QCOMPARE(db.bankEntries(bank).size(), 2);
      QCOMPARE(readAll(backup), original); // earlier backup is never overwritten

      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("ALTER TABLE accounts DROP COLUMN opening_date")));
      QVERIFY(q.exec(QStringLiteral(
          "CREATE TRIGGER fail_opening BEFORE UPDATE ON accounts "
          "BEGIN SELECT RAISE(ABORT, 'synthetic migration failure'); END")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 1")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    }
    const QByteArray beforeFailure = readAll(path);
    {
      Database db;
      QVERIFY(!db.unlockEncrypted(path, kPassword));
      QVERIFY(db.lastError().contains(QStringLiteral("synthetic migration failure")));
      QCOMPARE(readAll(path), beforeFailure);
    }
    checkNoPlaintext(dir.path());
  }

  void reconcileHistoryMigrationKeepsEncryptedBackup() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 bank = 0;
    qint64 clearedId = 0;
    {
      Database db;
      create(db, path);
      bank = *db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 10000, 0, QDate(2026, 12, 31)});
      BankEntry e;
      e.accountId = bank;
      e.date = QDate(2027, 1, 4);
      e.amount = -2500;
      e.cleared = true;
      clearedId = *db.addBankEntry(e);
      e.date = QDate(2027, 1, 5);
      e.amount = 4000;
      e.reconciled = true;
      QVERIFY(db.addBankEntry(e));

      // Turn the ledger back into a schema 2 ledger.
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("DROP TABLE reconcile_history")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 2")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    }
    const QByteArray original = readAll(path);
    const QString backup = path + QStringLiteral(".pre-schema-2.bak");
    QVERIFY(!QFile::exists(backup));
    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(readAll(backup), original);
      const auto rows = db.bankEntries(bank);
      QCOMPARE(rows.size(), 2);
      QVERIFY(rows.at(0).cleared && !rows.at(0).reconciled);
      QVERIFY(rows.at(1).cleared && rows.at(1).reconciled);
      QVERIFY(db.reconcileHistory(bank).isEmpty());
      QVERIFY(db.finishReconcile(bank, QDate(2027, 1, 31), 11500, {clearedId}));
      QCOMPARE(db.reconcileHistory(bank).size(), 1);
      db.close();
    }
    checkNoPlaintext(dir.path());
    {
      Database db;
      QVERIFY(db.unlockEncrypted(path, kPassword));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(db.reconcileHistory(bank).size(), 1);
      QCOMPARE(readAll(backup), original);
      QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files).size(), 1);
    }
    checkNoPlaintext(dir.path());
  }


  void entryHistoryMigrationKeepsEncryptedBackup() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 bank = 0;
    qint64 eid = 0;
    {
      Database db;
      create(db, path);
      bank = *db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 10000, 0, QDate(2026, 12, 31)});
      BankEntry e;
      e.accountId = bank;
      e.date = QDate(2027, 1, 4);
      e.description = QStringLiteral("Example entry");
      e.amount = -2500;
      eid = *db.addBankEntry(e);

      // Turn the ledger back into a schema 4 ledger.
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("DROP TABLE entry_history")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 4")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    }
    const QByteArray original = readAll(path);
    const QString backup = path + QStringLiteral(".pre-schema-4.bak");
    QVERIFY(!QFile::exists(backup));
    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(readAll(backup), original);
      QVERIFY(!readAll(backup).contains("SQLite format 3"));
      const auto rows = db.bankEntries(bank);
      QCOMPARE(rows.size(), 1);
      QCOMPARE(rows.first().amount, -2500);
      QVERIFY(db.liveEntryHistory(EntryKind::Bank, eid).isEmpty());
      BankEntry edited = rows.first();
      edited.amount = -2501;
      QVERIFY(db.updateBankEntry(edited));
      QVERIFY(db.deleteBankEntry(eid));
      QCOMPARE(db.entryHistory(EntryKind::Bank, eid).size(), 2);
      QVERIFY(db.save(true));
      db.close();
    }
    checkNoPlaintext(dir.path());
    {
      // History survives closing and reopening the encrypted ledger.
      Database db;
      QVERIFY(db.unlockEncrypted(path, kPassword));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      const auto h = db.entryHistory(EntryKind::Bank, eid);
      QCOMPARE(h.size(), 2);
      QVERIFY(!h.at(0).deleted);
      QVERIFY(h.at(1).deleted);
      QCOMPARE(h.at(1).snapshot.value(QStringLiteral("amount_cents")).toInteger(), -2501);
      QCOMPARE(db.deletedEntries(bank).size(), 1);
      QCOMPARE(readAll(backup), original);
      QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files).size(), 1);
    }
    checkNoPlaintext(dir.path());
  }

  void migrationBackupCollisionUsesTimestampAndKeepsExisting() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    const auto makeSchema4 = [&](Database &db) {
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("DROP TABLE entry_history")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 4")));
      q.finish();
      QVERIFY(db.save(true));
      db.close();
    };
    {
      Database db;
      create(db, path);
      makeSchema4(db);
    }
    // The backup of the previous migration, from schema 3 to schema 4.
    const QString earlier = path + QStringLiteral(".pre-schema-3.bak");
    const QByteArray earlierBytes("synthetic earlier schema 3 backup");
    writeAll(earlier, earlierBytes);
    const QString occupied = path + QStringLiteral(".pre-schema-4.bak");
    const QByteArray occupiedBytes("synthetic existing schema 4 backup");
    writeAll(occupied, occupiedBytes);

    const QRegularExpression stamped(QStringLiteral(
        "^ledger\\.sqlite\\.pre-schema-4-\\d{8}T\\d{6}Z(-\\d+)?\\.bak$"));
    QHash<QString, QByteArray> saved;
    for (int round = 0; round < 3; ++round) {
      const QByteArray original = readAll(path);
      {
        Database db;
        QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
        QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
        db.close();
      }
      int fresh = 0;
      const QStringList files = QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files);
      for (const QString &name : files) {
        if (name == QFileInfo(earlier).fileName() || name == QFileInfo(occupied).fileName())
          continue;
        QVERIFY2(stamped.match(name).hasMatch(), qPrintable(name));
        const QByteArray bytes = readAll(dir.filePath(name));
        if (saved.contains(name))
          QCOMPARE(bytes, saved.value(name));
        else {
          QCOMPARE(bytes, original);
          saved.insert(name, bytes);
          ++fresh;
        }
      }
      QCOMPARE(fresh, 1);
      QCOMPARE(readAll(earlier), earlierBytes);
      QCOMPARE(readAll(occupied), occupiedBytes);
      if (round == 0) {
        Database db;
        QVERIFY(db.unlockEncrypted(path, kPassword));
        makeSchema4(db);
      } else if (round == 1) {
        // Put the same old ledger back to repeat the identical migration.
        writeAll(path, original);
      }
    }
    checkNoPlaintext(dir.path());
  }

};

QTEST_GUILESS_MAIN(TstEncryption)
#include "tst_encryption.moc"
