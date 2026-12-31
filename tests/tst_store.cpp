#include "Database.hpp"
#include "EntryRules.hpp"
#include "Valuation.hpp"

#include <QSqlQuery>
#include <QTimeZone>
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

  // ---- 0.8.0 entry edit history ----
  void entryHistoryEditsRecordPriorValues() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2026, 4, 2);
    e.description = QStringLiteral("Example payee");
    e.amount = -2599;
    const qint64 eid = *db.addBankEntry(e);
    QVERIFY(db.liveEntryHistory(EntryKind::Bank, eid).isEmpty()); // creating is not a change

    BankEntry edited = *db.bankEntry(eid);
    edited.amount = -2600;
    edited.description = QStringLiteral("Example payee corrected");
    QVERIFY(db.updateBankEntry(edited));
    auto h = db.liveEntryHistory(EntryKind::Bank, eid);
    QCOMPARE(h.size(), 1);
    QVERIFY(!h.first().deleted);
    QCOMPARE(h.first().snapshot.value(QStringLiteral("amount_cents")).toInteger(), -2599);
    QCOMPARE(h.first().snapshot.value(QStringLiteral("description")).toString(), QStringLiteral("Example payee"));
    QCOMPARE(h.first().accountName, QStringLiteral("Sample Checking"));
    QCOMPARE(h.first().changedAt.timeZone(), QTimeZone::utc());
    QVERIFY(h.first().changedAt.isValid());

    // A save that changes nothing records nothing.
    QVERIFY(db.updateBankEntry(*db.bankEntry(eid)));
    QCOMPARE(db.liveEntryHistory(EntryKind::Bank, eid).size(), 1);

    // Cleared and reconciled ticks are not edits.
    QVERIFY(db.setBankEntryCleared(eid, true));
    QVERIFY(db.setBankEntryFlags(eid, true, true));
    BankEntry ticks = *db.bankEntry(eid);
    ticks.cleared = false;
    ticks.reconciled = false;
    QVERIFY(db.updateBankEntry(ticks));
    QCOMPARE(db.liveEntryHistory(EntryKind::Bank, eid).size(), 1);

    // Brokerage edits.
    const auto brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 0, QDate(2000, 1, 1)});
    BrokerageEntry b;
    b.accountId = brok;
    b.date = QDate(2026, 4, 4);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("ACME");
    b.shares = 2 * kSharesScale;
    b.costBasis = 5000;
    const qint64 bid = *db.addBrokerageEntry(b);
    BrokerageEntry be = *db.brokerageEntry(bid);
    QVERIFY(db.updateBrokerageEntry(be));
    QCOMPARE(db.liveEntryHistory(EntryKind::Brokerage, bid).size(), 0);
    be.shares = 3 * kSharesScale;
    be.costBasis = 7501;
    QVERIFY(db.updateBrokerageEntry(be));
    const auto bh = db.liveEntryHistory(EntryKind::Brokerage, bid);
    QCOMPARE(bh.size(), 1);
    QCOMPARE(bh.first().snapshot.value(QStringLiteral("shares_e6")).toInteger(), 2 * kSharesScale);
    QCOMPARE(bh.first().snapshot.value(QStringLiteral("cost_basis_cents")).toInteger(), 5000);
  }

  void entryHistoryDeleteRecordsFullSnapshot() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2026, 4, 3);
    e.type = QStringLiteral("check");
    e.number = QStringLiteral("101");
    e.description = QStringLiteral("Example payment");
    e.amount = -4001;
    e.notes = QStringLiteral("Example note");
    e.category = QStringLiteral("Example category");
    e.cleared = true;
    const qint64 eid = *db.addBankEntry(e);
    QVERIFY(db.deleteBankEntry(eid));
    QVERIFY(db.bankEntries(id).isEmpty());
    QVERIFY(!db.bankEntry(eid));
    const auto deleted = db.deletedEntries(id);
    QCOMPARE(deleted.size(), 1);
    const auto &s = deleted.first().snapshot;
    QVERIFY(deleted.first().deleted);
    QCOMPARE(deleted.first().entryId, eid);
    QCOMPARE(s.value(QStringLiteral("date")).toString(), QStringLiteral("2026-04-03"));
    QCOMPARE(s.value(QStringLiteral("type")).toString(), QStringLiteral("check"));
    QCOMPARE(s.value(QStringLiteral("number")).toString(), QStringLiteral("101"));
    QCOMPARE(s.value(QStringLiteral("description")).toString(), QStringLiteral("Example payment"));
    QCOMPARE(s.value(QStringLiteral("amount_cents")).toInteger(), -4001);
    QCOMPARE(s.value(QStringLiteral("notes")).toString(), QStringLiteral("Example note"));
    QCOMPARE(s.value(QStringLiteral("category")).toString(), QStringLiteral("Example category"));
    QVERIFY(s.value(QStringLiteral("cleared")).toBool());
    QVERIFY(!db.deleteBankEntry(eid)); // already gone: nothing recorded twice
    QCOMPARE(db.deletedEntries(id).size(), 1);

    // History is append-only.
    QSqlQuery q(db.db());
    QVERIFY(!q.exec(QStringLiteral("UPDATE entry_history SET change_type = 'edit'")));
    QVERIFY(!q.exec(QStringLiteral("DELETE FROM entry_history")));
    q.finish();
    QCOMPARE(db.deletedEntries(id).size(), 1);

    // An account with only deleted entries can be deleted; its history stays.
    QVERIFY(db.deleteAccount(id));
    QCOMPARE(db.deletedEntries(id).size(), 1);
    QCOMPARE(db.deletedEntries(id).first().accountName, QStringLiteral("Sample Checking"));
  }

  void entryHistoryReusedIdStartsNewLife() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2026, 4, 3);
    e.description = QStringLiteral("First");
    e.amount = -100;
    const qint64 first = *db.addBankEntry(e);
    QVERIFY(db.deleteBankEntry(first));
    e.description = QStringLiteral("Second");
    const qint64 second = *db.addBankEntry(e);
    QCOMPARE(second, first); // SQLite reused the id
    QVERIFY(db.liveEntryHistory(EntryKind::Bank, second).isEmpty());
    BankEntry s = *db.bankEntry(second);
    s.amount = -200;
    QVERIFY(db.updateBankEntry(s));
    const auto live = db.liveEntryHistory(EntryKind::Bank, second);
    QCOMPARE(live.size(), 1);
    QCOMPARE(live.first().snapshot.value(QStringLiteral("description")).toString(), QStringLiteral("Second"));
    const auto life = db.entryHistoryForLife(db.deletedEntries(id).first());
    QCOMPARE(life.size(), 1);
    QVERIFY(life.first().deleted);
  }

  void entryHistoryLeavesBalancesAndReconcileAlone() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    QVector<qint64> ids;
    for (int i = 0; i < 3; ++i) {
      BankEntry e;
      e.accountId = id;
      e.date = QDate(2026, 4, 2 + i);
      e.amount = 1000 + i;
      ids << *db.addBankEntry(e);
    }
    const Cents before = bankBalance(*db.account(id), db.bankEntries(id));
    BankEntry edit = *db.bankEntry(ids[1]);
    edit.amount = 2001;
    QVERIFY(db.updateBankEntry(edit));
    const Cents afterEdit = bankBalance(*db.account(id), db.bankEntries(id));
    QCOMPARE(afterEdit, before + 1000);
    QVERIFY(db.deleteBankEntry(ids[2]));
    QCOMPARE(bankBalance(*db.account(id), db.bankEntries(id)), afterEdit - 1002);
    QCOMPARE(db.entryCount(id), 2);

    // Reconcile sees only live entries.
    QVERIFY(db.setBankEntryCleared(ids[0], true));
    QVERIFY(db.setBankEntryCleared(ids[1], true));
    const Cents cleared = bankBalance(*db.account(id), db.bankEntries(id));
    QVERIFY(db.finishReconcile(id, QDate(2026, 4, 30), cleared, {ids[0], ids[1]}));
    QCOMPARE(db.reconcileHistory(id).size(), 1);
    for (const auto &e : db.bankEntries(id))
      QVERIFY(e.reconciled);
    // Finish and ticks add no entry history.
    QCOMPARE(db.liveEntryHistory(EntryKind::Bank, ids[0]).size(), 0);
    QCOMPARE(db.liveEntryHistory(EntryKind::Bank, ids[1]).size(), 1);

    // Brokerage cash is unchanged by history rows.
    const auto brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 5000, 0, QDate(2000, 1, 1)});
    BrokerageEntry b;
    b.accountId = brok;
    b.date = QDate(2026, 4, 4);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("ACME");
    b.shares = 2 * kSharesScale;
    b.costBasis = 5000;
    b.fees = 100;
    const qint64 bid = *db.addBrokerageEntry(b);
    b.type = QStringLiteral("div");
    b.costBasis = 333;
    b.fees = 0;
    const qint64 did = *db.addBrokerageEntry(b);
    const Cents cashBefore = brokerageCash(*db.account(brok), db.brokerageEntries(brok));
    QCOMPARE(cashBefore, 5000 - 5100 + 333);
    BrokerageEntry be = *db.brokerageEntry(did);
    be.notes = QStringLiteral("note only");
    QVERIFY(db.updateBrokerageEntry(be));
    QCOMPARE(brokerageCash(*db.account(brok), db.brokerageEntries(brok)), cashBefore);
    QVERIFY(db.deleteBrokerageEntry(bid));
    QCOMPARE(brokerageCash(*db.account(brok), db.brokerageEntries(brok)), cashBefore + 5100);
    QCOMPARE(db.deletedEntries(brok).size(), 1);
  }
};

QTEST_GUILESS_MAIN(TstStore)
#include "tst_store.moc"
