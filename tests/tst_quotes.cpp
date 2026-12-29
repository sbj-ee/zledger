#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "QuoteService.hpp"
#include "QuoteFreshness.hpp"
#include "YahooChartProvider.hpp"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QtTest>

using namespace zledger;

namespace {
const QByteArray kChartFixture = R"({"chart":{"result":[{"meta":{"currency":"USD","symbol":"ACME",
"gmtoffset":-18000,"regularMarketTime":1798491600,"regularMarketPrice":36.125},
"timestamp":[1797863400,1797949800,1798036200,1798122600,1798468200],
"indicators":{"quote":[{"close":[35.5,null,36.0,-1.0,36.25]}]}}],"error":null}})";
const QByteArray kNotFound = R"({"chart":{"result":null,"error":{"code":"Not Found","description":"No data found, symbol may be delisted"}}})";
} // namespace

class TstQuotes : public QObject {
  Q_OBJECT
private slots:
  void parseYahooQuote() {
    QString err;
    const auto q = YahooChartProvider::parseQuote(kChartFixture, QStringLiteral("ACME"), &err);
    QVERIFY2(q.has_value(), qPrintable(err));
    QCOMPARE(q->price, 361250);
    QCOMPARE(q->time.toSecsSinceEpoch(), 1798491600);
  }

  void parseYahooHistorySkipsInvalidCloses() {
    const auto rows = YahooChartProvider::parseHistory(kChartFixture, nullptr);
    QVERIFY(rows);
    QCOMPARE(rows->size(), 3); // null and -1.0 dropped
    QCOMPARE(rows->at(0).close, 355000);
    QCOMPARE(rows->at(0).date, QDate(2026, 12, 21));
    QCOMPARE(rows->at(2).close, 362500);
  }

  void parseYahooError() {
    QString err;
    QVERIFY(!YahooChartProvider::parseQuote(kNotFound, QStringLiteral("NOPE"), &err));
    QVERIFY(err.contains(QStringLiteral("No data found")));
    QVERIFY(!YahooChartProvider::parseQuote("not json", QStringLiteral("X"), nullptr));
  }

  void offlineFallsBackToCachedQuoteMarkedStale() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    const QDateTime t0 = QDateTime::fromSecsSinceEpoch(1798491600, QTimeZone::utc());
    fake.setQuote(QStringLiteral("ACME"), 361250, t0);
    const auto r = svc.refresh({QStringLiteral("ACME")}, t0);
    QCOMPARE(r.quotesUpdated, 1);

    auto p = svc.currentPrice(QStringLiteral("ACME"), t0.addSecs(60));
    QCOMPARE(p.source, ResolvedPrice::Source::Live);
    QVERIFY(!p.stale);
    QCOMPARE(p.price, 361250);

    // Offline: refresh fails, cache kept, price carried forward and stale.
    fake.setOffline(true);
    const auto r2 = svc.refresh({QStringLiteral("ACME")}, t0.addSecs(7200));
    QCOMPARE(r2.quotesFailed, 1);
    p = svc.currentPrice(QStringLiteral("ACME"), t0.addSecs(7200));
    QVERIFY(p.hasPrice());
    QCOMPARE(p.price, 361250);
    QVERIFY(p.stale);
    QCOMPARE(p.source, ResolvedPrice::Source::CachedQuote);
  }

  void missingQuoteCarriesForwardLastClose() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    svc.storeCloses(QStringLiteral("ACME"), {{QDate(2026, 3, 2), 100000}, {QDate(2026, 3, 3), 110000}, {QDate(2026, 3, 6), 120000}});
    // 2026-03-04 and 03-05 have no row: carry 03-03 forward, never zero.
    auto p = svc.priceOn(QStringLiteral("ACME"), QDate(2026, 3, 5));
    QCOMPARE(p.price, 110000);
    QVERIFY(p.stale);
    p = svc.priceOn(QStringLiteral("ACME"), QDate(2026, 3, 6));
    QCOMPARE(p.price, 120000);
    QVERIFY(!p.stale);
    // Before any stored close: no price (caller may use cost basis), not zero.
    p = svc.priceOn(QStringLiteral("ACME"), QDate(2026, 3, 1));
    QVERIFY(!p.hasPrice());
  }

  void tradingSessionFreshness() {
    const QTimeZone ny(QByteArrayLiteral("America/New_York"));
    auto at = [&ny](int month, int day, int hour, int minute = 0) {
      return QDateTime(QDate(2026, month, day), QTime(hour, minute), ny);
    };
    ResolvedPrice p;
    p.source = ResolvedPrice::Source::CachedQuote;
    p.price = 100000;
    p.asOf = at(12, 21, 15, 30).toUTC(); // Monday
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 21, 16)));
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 22, 15, 59)));
    QVERIFY(quoteOlderThanOneSession(p, at(12, 22, 16)));

    p.asOf = at(12, 18, 16).toUTC(); // Friday
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 19, 12)));
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 20, 12)));
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 21, 15, 59)));
    QVERIFY(quoteOlderThanOneSession(p, at(12, 21, 16)));

    p.asOf = at(12, 24, 13).toUTC(); // Thursday before Christmas Day
    QVERIFY(!isTradingDay(QDate(2026, 12, 25)));
    QVERIFY(!isTradingDay(QDate(2026, 4, 3))); // Good Friday
    QVERIFY(!isTradingDay(QDate(2026, 7, 3))); // Independence Day observed
    QVERIFY(isTradingDay(QDate(2026, 12, 31)));
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 28, 15, 59)));
    QVERIFY(quoteOlderThanOneSession(p, at(12, 28, 16)));

    p.source = ResolvedPrice::Source::HistoryClose;
    p.asOf = QDate(2026, 12, 18).startOfDay(QTimeZone::utc());
    QVERIFY(!quoteOlderThanOneSession(p, at(12, 21, 15, 59)));
    QVERIFY(quoteOlderThanOneSession(p, at(12, 21, 16)));
    QCOMPARE(priceTimeText(p), QStringLiteral("2026-12-18 (daily close)"));

    QVERIFY(quoteOlderThanOneSession(ResolvedPrice{}, at(12, 21, 10)));
  }

  void summaryUsesNewestQuoteAndReportsFailures() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    const QTimeZone ny(QByteArrayLiteral("America/New_York"));
    const QDateTime now(QDate(2026, 12, 22), QTime(12, 0), ny);
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    const auto broker = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 100000, 1, QDate(2000, 1, 1)});
    Valuator valuator(db, svc);
    // A brokerage account with no holdings still shows the muted line.
    auto empty = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(empty.visible);
    QVERIFY(!empty.stale);
    QCOMPARE(empty.text, QStringLiteral("No quotes yet"));

    for (const QString &symbol : {QStringLiteral("ACME"), QStringLiteral("BETA")}) {
      BrokerageEntry e;
      e.accountId = *broker;
      e.date = QDate(2026, 12, 1);
      e.type = QStringLiteral("buy");
      e.symbol = symbol;
      e.shares = kSharesScale;
      e.costBasis = 1000;
      QVERIFY(db.addBrokerageEntry(e));
    }

    // Fallbacks value the holdings, while the summary says no market quote exists.
    auto s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QCOMPARE(s.text, QStringLiteral("No quotes yet"));
    QVERIFY(!s.stale);

    const QDateTime older = now.addDays(-10);
    const QDateTime newer = now.addSecs(-3600);
    fake.setQuote(QStringLiteral("ACME"), 200000, older);
    fake.setQuote(QStringLiteral("BETA"), 300000, newer);
    QCOMPARE(svc.refresh({QStringLiteral("ACME"), QStringLiteral("BETA")}, now).quotesUpdated, 2);
    s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QVERIFY(!s.stale);
    QCOMPARE(s.text, QStringLiteral("Quotes as of %1").arg(newer.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))));
    QVERIFY(s.toolTip.contains(QStringLiteral("Older prices for ACME")));

    const Cents before = valuator.summary(now).total;
    QCOMPARE(before, Cents(10000 + 100000 - 2000 + 2000 + 3000));

    fake.setOffline(true);
    QCOMPARE(svc.refresh({QStringLiteral("BETA")}, now).quotesFailed, 1);
    {
      // The failure is stored in the ledger, so reopening the service keeps it.
      QuoteService reopened(db, fake);
      Valuator v2(db, reopened);
      s = summaryQuoteStatus(v2.summary(now), reopened, now);
      QVERIFY(s.stale);
      QVERIFY(s.text.contains(QStringLiteral("stale")));
      QVERIFY(s.toolTip.contains(QStringLiteral("BETA: offline")));
      QCOMPARE(v2.summary(now).total, before);
    }

    fake.setOffline(false);
    QCOMPARE(svc.refresh({QStringLiteral("BETA")}, now).quotesUpdated, 1);
    s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(!s.stale);

    const QDateTime later = now.addDays(14);
    s = summaryQuoteStatus(valuator.summary(later), svc, later);
    QVERIFY(s.stale);
    QVERIFY(s.toolTip.contains(QStringLiteral("more than one trading session old")));
    QCOMPARE(valuator.summary(later).total, before);
  }

  void summaryQuoteLineHasThreeStates() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    Valuator valuator(db, svc);

    // No brokerage accounts: the line is hidden.
    QVERIFY(!summaryQuoteStatus(valuator.summary(now), svc, now).visible);

    // A brokerage account whose value is $0.00 and that has no holdings.
    const auto broker = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 1, QDate(2000, 1, 1)});
    QVERIFY(broker);
    auto s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QVERIFY(!s.stale);
    QCOMPARE(s.text, QStringLiteral("No quotes yet"));

    // A holding with no stored market price is still "No quotes yet".
    BrokerageEntry buy;
    buy.accountId = *broker;
    buy.date = QDate(2026, 12, 1);
    buy.type = QStringLiteral("buy");
    buy.symbol = QStringLiteral("ACME");
    buy.shares = kSharesScale;
    buy.costBasis = 1000;
    QVERIFY(db.addBrokerageEntry(buy));
    s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QVERIFY(!s.stale);
    QCOMPARE(s.text, QStringLiteral("No quotes yet"));

    // Refresh failures are surfaced in the tooltip even before any quote exists.
    fake.setOffline(true);
    QCOMPARE(svc.refresh({QStringLiteral("ACME")}, now).quotesFailed, 1);
    s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QVERIFY(!s.stale);
    QCOMPARE(s.text, QStringLiteral("No quotes yet"));
    QVERIFY(s.toolTip.contains(QStringLiteral("The last refresh failed.")));
    QVERIFY(s.toolTip.contains(QStringLiteral("ACME: offline")));
    fake.setOffline(false);

    fake.setQuote(QStringLiteral("ACME"), 200000, now);
    QCOMPARE(svc.refresh({QStringLiteral("ACME")}, now).quotesUpdated, 1);
    s = summaryQuoteStatus(valuator.summary(now), svc, now);
    QVERIFY(s.visible);
    QVERIFY(!s.stale);
    QVERIFY(s.text.startsWith(QStringLiteral("Quotes as of ")));
  }

  void heldSymbolsHandlesSplitsAndMultipleAccounts() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    const auto acctA = db.addAccount({0, QStringLiteral("Account A"), AccountType::Brokerage, 0, 0, QDate(2026, 1, 1)});
    const auto acctB = db.addAccount({0, QStringLiteral("Account B"), AccountType::Brokerage, 0, 1, QDate(2026, 1, 1)});
    QVERIFY(acctA && acctB);

    // Pre-opening buy is excluded.
    BrokerageEntry pre;
    pre.accountId = *acctA;
    pre.date = QDate(2025, 12, 31);
    pre.type = QStringLiteral("buy");
    pre.symbol = QStringLiteral("OLDX");
    pre.shares = 5 * kSharesScale;
    pre.costBasis = 50000;
    QVERIFY(db.addBrokerageEntry(pre));

    // Buy 10, 2:1 split -> 20, sell 10 -> 10 still open.
    BrokerageEntry buy;
    buy.accountId = *acctA;
    buy.date = QDate(2026, 2, 1);
    buy.type = QStringLiteral("buy");
    buy.symbol = QStringLiteral("SPLT");
    buy.shares = 10 * kSharesScale;
    buy.costBasis = 100000;
    QVERIFY(db.addBrokerageEntry(buy));
    BrokerageEntry split = buy;
    split.date = QDate(2026, 3, 1);
    split.type = QStringLiteral("split");
    split.shares = 2 * kSharesScale;
    split.costBasis = 0;
    QVERIFY(db.addBrokerageEntry(split));
    BrokerageEntry sell = buy;
    sell.date = QDate(2026, 4, 1);
    sell.type = QStringLiteral("sell");
    QVERIFY(db.addBrokerageEntry(sell));

    // Closed position (buy 5, sell 5) is excluded.
    BrokerageEntry doneBuy = buy;
    doneBuy.symbol = QStringLiteral("DONE");
    doneBuy.shares = 5 * kSharesScale;
    QVERIFY(db.addBrokerageEntry(doneBuy));
    BrokerageEntry doneSell = doneBuy;
    doneSell.date = QDate(2026, 4, 1);
    doneSell.type = QStringLiteral("sell");
    QVERIFY(db.addBrokerageEntry(doneSell));

    // Open in A, stray sell clamped to 0 in B -> still held in A.
    BrokerageEntry crossA = buy;
    crossA.symbol = QStringLiteral("XACT");
    QVERIFY(db.addBrokerageEntry(crossA));
    BrokerageEntry crossB = crossA;
    crossB.accountId = *acctB;
    crossB.type = QStringLiteral("sell");
    QVERIFY(db.addBrokerageEntry(crossB));

    QCOMPARE(svc.heldSymbols(), QStringList({QStringLiteral("SPLT"), QStringLiteral("XACT")}));
  }

  void cancelInterruptsHungQuoteRequest() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QList<QTcpSocket *> held;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
      while (server.hasPendingConnections())
        held.append(server.nextPendingConnection());
    });

    YahooChartProvider provider(10000);
    provider.setBaseUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));

    QString err;
    std::optional<Quote> result;
    QElapsedTimer elapsed;
    elapsed.start();
    QThread *worker = QThread::create([&] { result = provider.fetchQuote(QStringLiteral("HANG"), &err); });
    worker->start();
    QTimer::singleShot(100, this, [&] { provider.cancel(); });
    QVERIFY(QTest::qWaitFor([&] { return worker->isFinished(); }, 3000));
    worker->wait();
    delete worker;

    QVERIFY(!result.has_value());
    QVERIFY2(err.contains(QStringLiteral("canceled")), qPrintable(err));
    QVERIFY2(elapsed.elapsed() < 3000, "cancel did not interrupt the hung request promptly");

    // Subsequent calls stay canceled until resetCancel() is called.
    err.clear();
    QVERIFY(!provider.fetchQuote(QStringLiteral("HANG"), &err).has_value());
    QVERIFY(err.contains(QStringLiteral("canceled")));

    provider.resetCancel();
    qDeleteAll(held);
  }

  void invalidClosesAreNeverStored() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    svc.storeCloses(QStringLiteral("ACME"), {{QDate(2026, 3, 2), 0}, {QDate(2026, 3, 3), -5}, {QDate(2026, 3, 4), 90000}});
    QCOMPARE(svc.history(QStringLiteral("ACME")).size(), 1);
    QVERIFY(!svc.storeQuote(Quote{QStringLiteral("ACME"), 0, QDateTime::currentDateTimeUtc()}, QDateTime::currentDateTimeUtc()));
  }

  void backfillsMidHistoryGaps() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService svc(db, fake);
    // Peer BETA has every trading day; ACME is missing 03-04 and 03-05 in the
    // middle of its range (the EquityTracker bug: incremental updates only
    // fetched from MAX(date)+1, so such gaps never healed).
    const QList<QDate> days = {QDate(2026, 3, 2), QDate(2026, 3, 3), QDate(2026, 3, 4),
                               QDate(2026, 3, 5), QDate(2026, 3, 6), QDate(2026, 3, 9)};
    for (const QDate d : days) {
      svc.storeCloses(QStringLiteral("BETA"), {{d, 500000}});
      fake.setClose(QStringLiteral("ACME"), d, 100000);
    }
    svc.storeCloses(QStringLiteral("ACME"), {{days[0], 100000}, {days[1], 100000}, {days[4], 100000}, {days[5], 100000}});

    const auto gaps = svc.findGaps(QStringLiteral("ACME"), {QStringLiteral("ACME"), QStringLiteral("BETA")});
    QCOMPARE(gaps.size(), 1);
    QCOMPARE(gaps.first().first, QDate(2026, 3, 4));
    QCOMPARE(gaps.first().second, QDate(2026, 3, 5));

    const QDateTime now = QDateTime(QDate(2026, 3, 9), QTime(22, 0), QTimeZone::utc());
    fake.setQuote(QStringLiteral("ACME"), 100000, now);
    const auto report = svc.refresh({QStringLiteral("ACME"), QStringLiteral("BETA")}, now);
    QCOMPARE(report.gapWindowsFetched, 1);
    QCOMPARE(svc.history(QStringLiteral("ACME")).size(), 6);
    QVERIFY(svc.findGaps(QStringLiteral("ACME"), {QStringLiteral("ACME"), QStringLiteral("BETA")}).isEmpty());

    bool sawGapRequest = false;
    for (const auto &req : fake.historyRequests()) {
      if (req.symbol == QLatin1String("ACME") && req.start == QDate(2026, 3, 4) && req.end == QDate(2026, 3, 5))
        sawGapRequest = true;
    }
    QVERIFY(sawGapRequest);
  }
};

QTEST_GUILESS_MAIN(TstQuotes)
#include "tst_quotes.moc"
