#include "Database.hpp"
#include "Reconcile.hpp"

#include <QTimeZone>
#include <QtTest>

using namespace zledger;

namespace {
// Synthetic test data only.
Account checking(Cents opening = 100000) {
  return Account{1, QStringLiteral("Sample Checking"), AccountType::Bank, opening, 0, QDate(2026, 12, 31)};
}

BankEntry entry(qint64 id, QDate date, Cents amount, bool cleared = false, bool reconciled = false) {
  BankEntry e;
  e.id = id;
  e.accountId = 1;
  e.date = date;
  e.amount = amount;
  e.cleared = cleared;
  e.reconciled = reconciled;
  return e;
}

qint64 addBank(Database &db, qint64 account, QDate date, Cents amount, bool cleared = false,
               bool reconciled = false) {
  BankEntry e = entry(0, date, amount, cleared, reconciled);
  e.accountId = account;
  const auto id = db.addBankEntry(e);
  return id ? *id : 0;
}
} // namespace

class TstReconcile : public QObject {
  Q_OBJECT
private slots:
  void candidatesAreUnreconciledWithinDates() {
    const Account a = checking();
    const QVector<BankEntry> entries = {
        entry(1, QDate(2026, 12, 20), 500),               // before opening: excluded
        entry(2, QDate(2027, 1, 2), 2500),                // uncleared
        entry(3, QDate(2027, 1, 5), -1200, true),         // cleared
        entry(4, QDate(2027, 1, 6), -300, true, true),    // reconciled: excluded
        entry(5, QDate(2027, 2, 1), -700),                // after statement: excluded
        entry(6, QDate(2027, 1, 31), 100),                // on statement date
    };
    const auto list = reconcileCandidates(a, entries, QDate(2027, 1, 31));
    QCOMPARE(list.size(), 3);
    QCOMPARE(list.at(0).id, 2);
    QCOMPARE(list.at(1).id, 3);
    QCOMPARE(list.at(2).id, 6);
  }

  void centsMathFromOpeningBalance() {
    const Account a = checking(100000);
    const QVector<BankEntry> entries = {
        entry(1, QDate(2027, 1, 2), 250050, true),
        entry(2, QDate(2027, 1, 5), -120025, true),
        entry(3, QDate(2027, 1, 6), -999, false),
        entry(4, QDate(2027, 1, 7), 1, true),
        entry(5, QDate(2026, 12, 1), 777777, true), // before opening: not counted
    };
    const auto s = reconcileStatus(a, entries, std::nullopt, QDate(2027, 1, 31), Cents(230026));
    QCOMPARE(s.startingBalance, Cents(100000));
    QCOMPARE(s.clearedBalance, Cents(230026));
    QCOMPARE(s.difference, Cents(0));
    QVERIFY(s.canFinish);

    const auto off = reconcileStatus(a, entries, std::nullopt, QDate(2027, 1, 31), Cents(230027));
    QCOMPARE(off.difference, Cents(1));
    QVERIFY(!off.canFinish);
  }

  void centsMathFromLastReconcile() {
    const Account a = checking(100000);
    ReconcileRecord last;
    last.id = 1;
    last.accountId = 1;
    last.statementDate = QDate(2027, 1, 31);
    last.endingBalance = 230026;
    const QVector<BankEntry> entries = {
        entry(1, QDate(2027, 1, 2), 250050, true, true),
        entry(2, QDate(2027, 2, 3), -5000, true),
        entry(3, QDate(2027, 2, 4), 12345, false),
    };
    const auto s = reconcileStatus(a, entries, last, QDate(2027, 2, 28), Cents(225026));
    QCOMPARE(s.startingBalance, Cents(230026));
    QCOMPARE(s.clearedBalance, Cents(225026));
    QCOMPARE(s.difference, Cents(0));
    QVERIFY(s.canFinish);
  }

  void legacyReconciledEntriesCountWithoutHistory() {
    const Account a = checking(100000);
    const QVector<BankEntry> entries = {
        entry(1, QDate(2027, 1, 2), 5000, true, true),
        entry(2, QDate(2027, 1, 3), -2000, true),
    };
    const auto s = reconcileStatus(a, entries, std::nullopt, QDate(2027, 1, 31), Cents(103000));
    QCOMPARE(s.startingBalance, Cents(105000));
    QCOMPARE(s.clearedBalance, Cents(103000));
    QVERIFY(s.canFinish);
  }

  void negativeBalancesAreExact() {
    const Account a = checking(-5000);
    const QVector<BankEntry> entries = {entry(1, QDate(2027, 1, 2), -1, true)};
    const auto s = reconcileStatus(a, entries, std::nullopt, QDate(2027, 1, 31), Cents(-5001));
    QCOMPARE(s.clearedBalance, Cents(-5001));
    QCOMPARE(s.difference, Cents(0));
    QVERIFY(s.canFinish);
  }

  void finishGating_data() {
    QTest::addColumn<QDate>("statementDate");
    QTest::addColumn<bool>("entered");
    QTest::addColumn<Cents>("statement");
    QTest::addColumn<bool>("hasLast");
    QTest::addColumn<bool>("canFinish");
    QTest::newRow("no statement balance") << QDate(2027, 1, 31) << false << Cents(0) << false << false;
    QTest::newRow("exact zero") << QDate(2027, 1, 31) << true << Cents(101000) << false << true;
    QTest::newRow("one cent over") << QDate(2027, 1, 31) << true << Cents(101001) << false << false;
    QTest::newRow("one cent under") << QDate(2027, 1, 31) << true << Cents(100999) << false << false;
    QTest::newRow("before opening") << QDate(2026, 12, 30) << true << Cents(100000) << false << false;
    QTest::newRow("on opening date") << QDate(2026, 12, 31) << true << Cents(100000) << false << true;
    QTest::newRow("same as last statement") << QDate(2027, 1, 31) << true << Cents(101000) << true << false;
    QTest::newRow("before last statement") << QDate(2027, 1, 15) << true << Cents(101000) << true << false;
    QTest::newRow("after last statement") << QDate(2027, 2, 28) << true << Cents(102000) << true << true;
  }

  void finishGating() {
    QFETCH(QDate, statementDate);
    QFETCH(bool, entered);
    QFETCH(Cents, statement);
    QFETCH(bool, hasLast);
    QFETCH(bool, canFinish);
    const Account a = checking(100000);
    const QVector<BankEntry> entries = {entry(1, QDate(2027, 1, 2), 1000, true)};
    std::optional<ReconcileRecord> last;
    if (hasLast) {
      ReconcileRecord r;
      r.accountId = 1;
      r.statementDate = QDate(2027, 1, 31);
      r.endingBalance = 101000;
      last = r;
    }
    const auto s = reconcileStatus(a, entries, last, statementDate, entered ? std::optional<Cents>(statement) : std::nullopt);
    QCOMPARE(s.canFinish, canFinish);
    QCOMPARE(s.blockReason.isEmpty(), canFinish);
  }

  void brokerageCannotFinish() {
    Account a = checking();
    a.type = AccountType::Brokerage;
    const auto s = reconcileStatus(a, {}, std::nullopt, QDate(2027, 1, 31), Cents(100000));
    QVERIFY(!s.canFinish);
  }

  void finishMarksTickedEntriesAndRecordsHistory() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    const qint64 deposit = addBank(db, id, QDate(2027, 1, 2), 25000, true);
    const qint64 check = addBank(db, id, QDate(2027, 1, 5), -4000, true);
    const qint64 pending = addBank(db, id, QDate(2027, 1, 6), -1500, false);
    QVERIFY(deposit && check && pending);
    QVERIFY(db.reconcileHistory(id).isEmpty());
    QVERIFY(!db.lastReconcile(id).has_value());

    const QDateTime finished(QDate(2027, 2, 1), QTime(9, 30), QTimeZone::utc());
    QVERIFY2(db.finishReconcile(id, QDate(2027, 1, 31), 121000, {deposit, check}, finished), qPrintable(db.lastError()));

    const auto rows = db.bankEntries(id);
    QCOMPARE(rows.size(), 3);
    QVERIFY(rows.at(0).reconciled && rows.at(0).cleared);
    QVERIFY(rows.at(1).reconciled && rows.at(1).cleared);
    QVERIFY(!rows.at(2).reconciled && !rows.at(2).cleared);

    const auto history = db.reconcileHistory(id);
    QCOMPARE(history.size(), 1);
    QCOMPARE(history.first().statementDate, QDate(2027, 1, 31));
    QCOMPARE(history.first().endingBalance, Cents(121000));
    QCOMPARE(history.first().finishedAt.toUTC(), finished);
    QCOMPARE(db.lastReconcile(id)->endingBalance, Cents(121000));

    // A second reconcile starts from the last ending balance.
    const qint64 later = addBank(db, id, QDate(2027, 2, 3), -1000, true);
    QVERIFY(db.finishReconcile(id, QDate(2027, 2, 28), 120000, {later}));
    QCOMPARE(db.reconcileHistory(id).size(), 2);
    QCOMPARE(db.lastReconcile(id)->statementDate, QDate(2027, 2, 28));
    const auto account = *db.account(id);
    const auto s = reconcileStatus(account, db.bankEntries(id), db.lastReconcile(id), QDate(2027, 3, 31), Cents(118500));
    QCOMPARE(s.startingBalance, Cents(120000));
    QCOMPARE(s.clearedBalance, Cents(120000));
    QCOMPARE(s.difference, Cents(-1500));
    QVERIFY(!s.canFinish);
  }

  void finishIsAtomic() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2026, 12, 31)});
    const qint64 a = addBank(db, id, QDate(2027, 1, 2), 100, true);
    QVERIFY(!db.finishReconcile(id, QDate(2027, 1, 31), 100, {a, 999999}));
    QVERIFY(!db.bankEntries(id).first().reconciled);
    QVERIFY(db.reconcileHistory(id).isEmpty());
  }

  void clearedTickPersistsAlone() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2026, 12, 31)});
    const qint64 a = addBank(db, id, QDate(2027, 1, 2), 100);
    QVERIFY(db.setBankEntryCleared(a, true));
    QVERIFY(db.bankEntries(id).first().cleared);
    QVERIFY(!db.bankEntries(id).first().reconciled);
    QVERIFY(db.setBankEntryCleared(a, false));
    QVERIFY(!db.bankEntries(id).first().cleared);
  }

  void historyIsPerAccount() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto one = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2026, 12, 31)});
    const auto two = *db.addAccount({0, QStringLiteral("Sample Savings"), AccountType::Bank, 0, 1, QDate(2026, 12, 31)});
    QVERIFY(db.finishReconcile(one, QDate(2027, 1, 31), 0, {}));
    QVERIFY(db.reconcileHistory(two).isEmpty());
    QCOMPARE(db.reconcileHistory(one).size(), 1);
  }
};

QTEST_GUILESS_MAIN(TstReconcile)
#include "tst_reconcile.moc"
