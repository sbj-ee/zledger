#include "Database.hpp"
#include "EntryRules.hpp"
#include "Valuation.hpp"

#include <QSqlQuery>
#include <QtTest>

using namespace zledger;

class TstStore : public QObject {
  Q_OBJECT
private slots:
  void migratesAndRoundTrips() {
    Database db;
    QVERIFY2(db.open(QStringLiteral(":memory:")), qPrintable(db.lastError()));
    QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);

    Account bank{0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)};
    Account brok{0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1, QDate(2000, 1, 1)};
    const auto bankId = db.addAccount(bank);
    const auto brokId = db.addAccount(brok);
    QVERIFY(bankId && brokId);
    QCOMPARE(db.accounts().size(), 2);
    QCOMPARE(db.account(*brokId)->type, AccountType::Brokerage);

    BankEntry e;
    e.accountId = *bankId;
    e.date = QDate(2026, 1, 5);
    e.type = QStringLiteral("check");
    e.number = QStringLiteral("101");
    e.description = QStringLiteral("Example payee");
    e.amount = -2599;
    e.cleared = true;
    QVERIFY2(db.addBankEntry(e), qPrintable(db.lastError()));
    const auto rows = db.bankEntries(*bankId);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().amount, -2599);
    QCOMPARE(rows.first().date, QDate(2026, 1, 5));
    QVERIFY(rows.first().cleared);

    BrokerageEntry b;
    b.accountId = *brokId;
    b.date = QDate(2026, 1, 6);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("ACME");
    b.shares = 10 * kSharesScale;
    b.costBasis = 100000;
    QVERIFY(db.addBrokerageEntry(b));
    QCOMPARE(db.brokerageEntries(*brokId).size(), 1);

    QVERIFY(db.setSetting(QStringLiteral("quote_refresh_minutes"), QStringLiteral("30")));
    QCOMPARE(db.setting(QStringLiteral("quote_refresh_minutes")), QStringLiteral("30"));
  }

  void singleUserEnforced() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    QSqlQuery q(db.db());
    QVERIFY(q.exec(QStringLiteral("INSERT INTO auth_user (id, password_hash) VALUES (1, 'x')")));
    QVERIFY(!q.exec(QStringLiteral("INSERT INTO auth_user (id, password_hash) VALUES (2, 'y')")));
    QVERIFY(!q.exec(QStringLiteral("INSERT INTO auth_user (id, password_hash) VALUES (1, 'z')")));
  }

  void rejectsInvalidAccountType() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    QSqlQuery q(db.db());
    QVERIFY(!q.exec(QStringLiteral("INSERT INTO accounts (name, type) VALUES ('x', 'cash')")));
  }
  void accountOrder() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto a = db.addAccount({0, QStringLiteral("Account A"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    const auto b = db.addAccount({0, QStringLiteral("Account B"), AccountType::Brokerage, 0, 0, QDate(2000, 1, 1)});
    const auto c = db.addAccount({0, QStringLiteral("Account C"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    auto order = [&] {
      QStringList out;
      for (const auto &x : db.accounts())
        out << x.name;
      return out;
    };
    QCOMPARE(order(), QStringList({"Account A", "Account B", "Account C"}));
    QVERIFY(db.moveAccount(*c, -1));
    QCOMPARE(order(), QStringList({"Account A", "Account C", "Account B"}));
    QVERIFY(db.moveAccount(*a, 1));
    QCOMPARE(order(), QStringList({"Account C", "Account A", "Account B"}));
    QVERIFY(!db.moveAccount(*c, -1));
    QVERIFY(!db.moveAccount(*b, 1));
    QVERIFY(!db.moveAccount(999, 1));
    QVERIFY(!db.moveAccount(*a, 2));
  }

  void accountCrudAndDeleteGuard() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto a = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    const auto b = db.addAccount({0, QStringLiteral("Sample Savings"), AccountType::Bank, 20000, 0, QDate(2000, 1, 1)});
    const auto c = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 0, QDate(2000, 1, 1)});
    QVERIFY(a && b && c);
    QCOMPARE(db.accounts().last().name, QStringLiteral("Sample Brokerage"));
    QCOMPARE(db.accounts().last().sortOrder, 2);

    Account edited = *db.account(*a);
    edited.name = QStringLiteral("Sample Checking Edited");
    edited.startingBalance = 15000;
    QVERIFY(db.updateAccount(edited));
    QCOMPARE(db.account(*a)->name, QStringLiteral("Sample Checking Edited"));
    QCOMPARE(db.account(*a)->startingBalance, 15000);
    QCOMPARE(db.account(*a)->sortOrder, db.accounts().first().sortOrder);

    BankEntry e;
    e.accountId = *b;
    e.date = QDate(2026, 4, 1);
    e.amount = -500;
    QVERIFY(db.addBankEntry(e));
    QCOMPARE(db.entryCount(*b), 1);
    QVERIFY(!db.deleteAccount(*b));
    QVERIFY(db.lastError().contains(QStringLiteral("1 entry")));
    QCOMPARE(db.accounts().size(), 3);

    Account changeType = *db.account(*b);
    changeType.type = AccountType::Brokerage;
    QVERIFY(!db.updateAccount(changeType));

    QVERIFY(db.deleteAccount(*c));
    QCOMPARE(db.accounts().size(), 2);
    QVERIFY(!db.deleteAccount(9999));
  }

  void entryCrudAndRunningBalance() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    BankEntry deposit;
    deposit.accountId = *id;
    deposit.date = QDate(2026, 4, 2);
    deposit.description = QStringLiteral("Example deposit");
    deposit.amount = 2500;
    deposit.category = QStringLiteral("Income");
    const auto depositId = db.addBankEntry(deposit);
    BankEntry payment;
    payment.accountId = *id;
    payment.date = QDate(2026, 4, 3);
    payment.description = QStringLiteral("Example payment");
    payment.amount = -400;
    const auto paymentId = db.addBankEntry(payment);
    QVERIFY(depositId && paymentId);

    auto rows = db.bankEntries(*id);
    QCOMPARE(rows.size(), 2);
    QCOMPARE(runningBalances(*db.account(*id), rows), QVector<Cents>({12500, 12100}));

    rows[1].amount = -900;
    rows[1].notes = QStringLiteral("Updated");
    QVERIFY(db.updateBankEntry(rows[1]));
    rows = db.bankEntries(*id);
    QCOMPARE(rows[1].amount, -900);
    QCOMPARE(rows[1].notes, QStringLiteral("Updated"));
    QCOMPARE(runningBalances(*db.account(*id), rows), QVector<Cents>({12500, 11600}));

    QVERIFY(db.deleteBankEntry(*depositId));
    rows = db.bankEntries(*id);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(runningBalances(*db.account(*id), rows), QVector<Cents>({9100}));

    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 0, QDate(2000, 1, 1)});
    BrokerageEntry buy;
    buy.accountId = *brok;
    buy.date = QDate(2026, 4, 4);
    buy.type = QStringLiteral("buy");
    buy.symbol = QStringLiteral("ACME");
    buy.shares = 2 * kSharesScale;
    buy.costBasis = 5000;
    buy.fees = 100;
    const auto buyId = db.addBrokerageEntry(buy);
    QVERIFY(buyId);
    buy.id = *buyId;
    buy.shares = 3 * kSharesScale;
    buy.pricePerShare = 250000;
    QVERIFY(db.updateBrokerageEntry(buy));
    QCOMPARE(db.brokerageEntries(*brok).first().shares, 3 * kSharesScale);
    QCOMPARE(*db.brokerageEntries(*brok).first().pricePerShare, 250000);
    QVERIFY(db.deleteBrokerageEntry(*buyId));
    QVERIFY(db.brokerageEntries(*brok).isEmpty());
  }

  void inlineFlagsPersist() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    BankEntry e;
    e.accountId = *id;
    e.date = QDate(2026, 4, 5);
    e.amount = 100;
    const auto entryId = db.addBankEntry(e);
    QVERIFY(db.setBankEntryFlags(*entryId, true, false));
    auto row = db.bankEntries(*id).first();
    QVERIFY(row.cleared);
    QVERIFY(!row.reconciled);
    QVERIFY(db.setBankEntryFlags(*entryId, true, true));
    row = db.bankEntries(*id).first();
    QVERIFY(row.cleared);
    QVERIFY(row.reconciled);
    QVERIFY(db.setBankEntryFlags(*entryId, false, true));
    row = db.bankEntries(*id).first();
    QVERIFY(!row.cleared);
    QVERIFY(row.reconciled);
  }

  void validationRules() {
    Cents cents = -1;
    QVERIFY(!validateAccount(QStringLiteral("  "), QStringLiteral("1.00"), &cents).isEmpty());
    QVERIFY(validateAccount(QStringLiteral("Sample"), QString(), &cents).isEmpty());
    QCOMPARE(cents, 0);
    QVERIFY(validateAccount(QStringLiteral("Sample"), QStringLiteral("12.34"), &cents).isEmpty());
    QCOMPARE(cents, 1234);
    QVERIFY(!validateAccount(QStringLiteral("Sample"), QStringLiteral("1.234"), &cents).isEmpty());

    QVERIFY(!validateDate(QDate()).isEmpty());
    QVERIFY(validateDate(QDate(2026, 4, 1)).isEmpty());

    QVERIFY(!validateBankAmount(QString(), &cents).isEmpty());
    QVERIFY(!validateBankAmount(QStringLiteral("1.234"), &cents).isEmpty());
    QVERIFY(validateBankAmount(QStringLiteral("-25.99"), &cents).isEmpty());
    QCOMPARE(cents, -2599);

    SharesE6 shares = 0;
    QVERIFY(validateShares(QStringLiteral("1.234567"), &shares, true).isEmpty());
    QCOMPARE(shares, 1234567);
    QVERIFY(!validateShares(QStringLiteral("1.2345678"), &shares, true).isEmpty());
    QVERIFY(!validateShares(QStringLiteral("-1"), &shares, true).isEmpty());
    QVERIFY(!validateShares(QString(), &shares, true).isEmpty());

    std::optional<PriceE4> price;
    QVERIFY(validatePrice(QString(), &price).isEmpty());
    QVERIFY(!price);
    QVERIFY(!validatePrice(QStringLiteral("1.23456"), &price).isEmpty());

    std::optional<qint64> transfer;
    QVERIFY(validateTransferLink(QString(), &transfer).isEmpty());
    QVERIFY(!transfer);
    QVERIFY(!validateTransferLink(QStringLiteral("abc"), &transfer).isEmpty());
    QVERIFY(validateTransferLink(QStringLiteral("7"), &transfer).isEmpty());
    QCOMPARE(*transfer, 7);

    QCOMPARE(normalizeSymbol(QStringLiteral(" acme ")), QStringLiteral("ACME"));
    QVERIFY(isBrokerageType(QStringLiteral("reinvest")));
    QVERIFY(!isBrokerageType(QStringLiteral("dividend")));
  }
};

QTEST_GUILESS_MAIN(TstStore)
#include "tst_store.moc"
