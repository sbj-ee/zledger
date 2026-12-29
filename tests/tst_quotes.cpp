#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "QuoteService.hpp"
#include "YahooChartProvider.hpp"

#include <QSqlQuery>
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
