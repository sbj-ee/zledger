// Schema 7: row versions for optimistic concurrency and the history device.
// Synthetic data only.
#include "Auth.hpp"
#include "Database.hpp"

#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic schema7 password");

void create(Database &db, const QString &path) {
  db.attachEncryptedPath(path);
  AuthManager auth(db);
  QVERIFY(auth.setUp(kPassword));
  QCOMPARE(auth.signIn(kPassword, QString(), 1000), SignInResult::Ok);
}
} // namespace

class TstSchema7 : public QObject {
  Q_OBJECT
private slots:
  void newLedgerIsSchema7() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    QCOMPARE(db.schemaVersion(), 7);
  }

  void versionsStartAtOneAndBumpOnUpdate() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    const qint64 checking = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, {}});
    QCOMPARE(db.rowVersion(QStringLiteral("accounts"), checking), 1);
    Account a = *db.account(checking);
    a.name = QStringLiteral("Sample Checking Renamed");
    QVERIFY(db.updateAccount(a));
    QCOMPARE(db.rowVersion(QStringLiteral("accounts"), checking), 2);

    BankEntry e;
    e.accountId = checking;
    e.date = QDate(2026, 12, 1);
    e.description = QStringLiteral("Synthetic");
    e.amount = -1234;
    const qint64 id = *db.addBankEntry(e);
    QCOMPARE(db.rowVersion(QStringLiteral("bank_entries"), id), 1);
    e = *db.bankEntry(id);
    e.amount = -1300;
    QVERIFY(db.updateBankEntry(e));
    QCOMPARE(db.rowVersion(QStringLiteral("bank_entries"), id), 2);
    QVERIFY(db.setBankEntryCleared(id, true));
    QCOMPARE(db.rowVersion(QStringLiteral("bank_entries"), id), 3);
    QVERIFY(db.deleteBankEntry(id));
    QCOMPARE(db.rowVersion(QStringLiteral("bank_entries"), id), 0);
    QCOMPARE(db.rowVersion(QStringLiteral("settings"), 1), -1);
  }

  void brokerageHoldingsAndTransfersHaveVersions() {
    QTemporaryDir dir;
    Database db;
    create(db, dir.filePath("ledger.sqlite"));
    const qint64 brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 0, {}});
    BrokerageEntry b;
    b.accountId = brok;
    b.date = QDate(2026, 12, 3);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("SYNT");
    b.shares = 1000000;
    const qint64 id = *db.addBrokerageEntry(b);
    QCOMPARE(db.rowVersion(QStringLiteral("brokerage_entries"), id), 1);
    b = *db.brokerageEntry(id);
    b.notes = QStringLiteral("synthetic note");
    QVERIFY(db.updateBrokerageEntry(b));
    QCOMPARE(db.rowVersion(QStringLiteral("brokerage_entries"), id), 2);
    const auto holdings = db.securities();
    QCOMPARE(holdings.size(), 1);
    QCOMPARE(db.rowVersion(QStringLiteral("securities"), holdings.first().id), 1);
    Security s = holdings.first();
    s.name = QStringLiteral("Synthetic Holding");
    QVERIFY(db.updateSecurity(s));
    QCOMPARE(db.rowVersion(QStringLiteral("securities"), holdings.first().id), 2);
  }

  void historyRecordsDevice() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 id = 0;
    {
      Database db;
      create(db, path);
      const qint64 checking = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, {}});
      BankEntry e;
      e.accountId = checking;
      e.date = QDate(2026, 12, 1);
      e.amount = -100;
      id = *db.addBankEntry(e);
      e = *db.bankEntry(id);
      e.amount = -200;
      QVERIFY(db.updateBankEntry(e)); // local change: no device
      db.setHistoryDevice(QStringLiteral("test-device"));
      e = *db.bankEntry(id);
      e.amount = -300;
      QVERIFY(db.updateBankEntry(e));
      QVERIFY(db.save(true));
      db.close();
    }
    Database db;
    QVERIFY(db.unlockEncrypted(path, kPassword));
    const auto h = db.entryHistory(EntryKind::Bank, id);
    QCOMPARE(h.size(), 2);
    QVERIFY(h[0].device.isEmpty());
    QCOMPARE(h[1].device, QStringLiteral("test-device"));
  }

  void versionsPersistAcrossReopen() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 id = 0;
    {
      Database db;
      create(db, path);
      const qint64 checking = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, {}});
      BankEntry e;
      e.accountId = checking;
      e.date = QDate(2026, 12, 1);
      e.amount = -100;
      id = *db.addBankEntry(e);
      e = *db.bankEntry(id);
      e.amount = -200;
      QVERIFY(db.updateBankEntry(e));
      QVERIFY(db.save(true));
      db.close();
    }
    Database db;
    QVERIFY(db.unlockEncrypted(path, kPassword));
    QCOMPARE(db.rowVersion(QStringLiteral("bank_entries"), id), 2);
  }
};

QTEST_GUILESS_MAIN(TstSchema7)
#include "tst_schema7.moc"
