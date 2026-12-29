#include "Auth.hpp"
#include "Database.hpp"

#include <QDir>
#include <QFile>
#include <QSqlQuery>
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
      const auto id = db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 12345, 0});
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
    QVERIFY(db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 500, 0}));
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
    QVERIFY(db.addAccount({0, QString::fromLatin1(kMarker), AccountType::Bank, 500, 0}));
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
      const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 1000, 0});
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
};

QTEST_GUILESS_MAIN(TstEncryption)
#include "tst_encryption.moc"
