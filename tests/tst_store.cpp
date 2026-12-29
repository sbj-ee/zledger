#include "Database.hpp"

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

    Account bank{0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0};
    Account brok{0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1};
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
    const auto a = db.addAccount({0, QStringLiteral("Account A"), AccountType::Bank, 0, 0});
    const auto b = db.addAccount({0, QStringLiteral("Account B"), AccountType::Brokerage, 0, 0});
    const auto c = db.addAccount({0, QStringLiteral("Account C"), AccountType::Bank, 0, 0});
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
};

QTEST_GUILESS_MAIN(TstStore)
#include "tst_store.moc"
