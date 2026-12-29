#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "QuoteService.hpp"
#include "Valuation.hpp"

#include <QtTest>

using namespace zledger;

class TstValuation : public QObject {
  Q_OBJECT
private slots:
  void bankBalanceAndRunning() {
    Account a{1, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)};
    BankEntry d;
    d.amount = 25050;
    BankEntry w;
    w.amount = -7599;
    const QVector<BankEntry> entries = {d, w};
    QCOMPARE(bankBalance(a, entries), 117451);
    const auto run = runningBalances(a, entries);
    QCOMPARE(run.size(), 2);
    QCOMPARE(run.at(0), 125050);
    QCOMPARE(run.at(1), 117451);
  }

  void summaryUsesLiveQuotesAndNeverZeroForMissing() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    Valuator val(db, svc);

    const auto bankId = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)});
    BankEntry e;
    e.accountId = *bankId;
    e.date = QDate(2026, 3, 2);
    e.amount = -20000;
    db.addBankEntry(e);

    const auto brokId = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1, QDate(2000, 1, 1)});
    BrokerageEntry buy;
    buy.accountId = *brokId;
    buy.date = QDate(2026, 3, 2);
    buy.type = QStringLiteral("buy");
    buy.symbol = QStringLiteral("ACME");
    buy.shares = 10 * kSharesScale;
    buy.costBasis = 20000; // $200.00 total -> $20.00/share
    db.addBrokerageEntry(buy);
    BrokerageEntry buy2 = buy;
    buy2.symbol = QStringLiteral("NOPX"); // never gets a quote
    buy2.shares = 2 * kSharesScale;
    buy2.costBasis = 10000; // $50.00/share
    db.addBrokerageEntry(buy2);

    const QDateTime now = QDateTime::fromSecsSinceEpoch(1798491600, QTimeZone::utc());
    fake.setQuote(QStringLiteral("ACME"), 300000, now); // $30.00
    svc.refresh({QStringLiteral("ACME")}, now);

    Summary s = val.summary(now.addSecs(30));
    QCOMPARE(s.accounts.size(), 2);
    QCOMPARE(s.accounts.at(0).value, 80000); // bank: 1000 - 200
    // brokerage: cash 500 - 200 - 100 = 200; ACME 10*30 = 300; NOPX at cost 2*50 = 100
    QCOMPARE(s.accounts.at(1).cash, 20000);
    QCOMPARE(s.accounts.at(1).value, 20000 + 30000 + 10000);
    QCOMPARE(s.total, 80000 + 60000);
    QVERIFY(!s.incomplete);

    const auto &holdings = s.accounts.at(1).holdings;
    QCOMPARE(holdings.size(), 2);
    for (const auto &h : holdings) {
      QVERIFY(h.price.hasPrice());
      QVERIFY(h.marketValue > 0);
      if (h.position.symbol == QLatin1String("NOPX")) {
        QCOMPARE(h.price.source, ResolvedPrice::Source::CostBasis);
        QVERIFY(h.price.stale);
      }
    }
  }

  void historyGapDoesNotZeroHolding() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    svc.storeCloses(QStringLiteral("ACME"), {{QDate(2026, 3, 2), 250000}});
    // Later date with no row for ACME: forward-filled.
    const auto p = svc.priceOn(QStringLiteral("ACME"), QDate(2026, 3, 10));
    QVERIFY(p.hasPrice());
    QCOMPARE(marketValueCents(4 * kSharesScale, p.price), 10000);
  }
};

QTEST_GUILESS_MAIN(TstValuation)
#include "tst_valuation.moc"
