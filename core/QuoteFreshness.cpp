#include "QuoteFreshness.hpp"

#include <QMap>
#include <QSet>
#include <QTimeZone>

namespace zledger {
namespace {

QTimeZone marketZone() {
  const QTimeZone z(QByteArrayLiteral("America/New_York"));
  return z.isValid() ? z : QTimeZone::utc();
}

QDate nthWeekday(int year, int month, int weekday, int n) {
  QDate d(year, month, 1);
  while (d.dayOfWeek() != weekday)
    d = d.addDays(1);
  return d.addDays(7 * (n - 1));
}

QDate goodFriday(int y) {
  // Gregorian Easter, less two days.
  const int a = y % 19, b = y / 100, c = y % 100;
  const int d = b / 4, e = b % 4, f = (b + 8) / 25;
  const int g = (b - f + 1) / 3;
  const int h = (19 * a + b - d - g + 15) % 30;
  const int i = c / 4, k = c % 4;
  const int l = (32 + 2 * e + 2 * i - h - k) % 7;
  const int m = (a + 11 * h + 22 * l) / 451;
  const int month = (h + l - 7 * m + 114) / 31;
  const int day = ((h + l - 7 * m + 114) % 31) + 1;
  return QDate(y, month, day).addDays(-2);
}

QDate observed(QDate d) {
  if (d.dayOfWeek() == Qt::Saturday)
    return d.addDays(-1);
  if (d.dayOfWeek() == Qt::Sunday)
    return d.addDays(1);
  return d;
}

bool hasMarketTime(const ResolvedPrice &p) {
  return p.hasPrice() && p.asOf.isValid() &&
         (p.source == ResolvedPrice::Source::Live || p.source == ResolvedPrice::Source::CachedQuote ||
          p.source == ResolvedPrice::Source::HistoryClose);
}

QDate marketDate(const ResolvedPrice &p) {
  if (p.source == ResolvedPrice::Source::HistoryClose)
    return p.asOf.toUTC().date();
  return p.asOf.toTimeZone(marketZone()).date();
}

QDateTime comparableTime(const ResolvedPrice &p) {
  if (p.source == ResolvedPrice::Source::HistoryClose)
    return QDateTime(p.asOf.toUTC().date(), QTime(16, 0), marketZone());
  return p.asOf;
}

} // namespace

bool isTradingDay(QDate date) {
  if (date.dayOfWeek() == Qt::Saturday || date.dayOfWeek() == Qt::Sunday)
    return false;
  const int y = date.year();
  QDate lastMay(y, 5, 31);
  while (lastMay.dayOfWeek() != Qt::Monday)
    lastMay = lastMay.addDays(-1);

  QDate newYear(y, 1, 1);
  if (newYear.dayOfWeek() == Qt::Sunday)
    newYear = newYear.addDays(1); // A Saturday New Year's Day is not moved to the previous Friday.

  const QList<QDate> holidays = {
      newYear,
      nthWeekday(y, 1, Qt::Monday, 3),  // Martin Luther King Jr. Day
      nthWeekday(y, 2, Qt::Monday, 3),  // Washington's Birthday
      goodFriday(y),
      lastMay,                          // Memorial Day
      y >= 2022 ? observed(QDate(y, 6, 19)) : QDate(), // Juneteenth
      observed(QDate(y, 7, 4)),
      nthWeekday(y, 9, Qt::Monday, 1),  // Labor Day
      nthWeekday(y, 11, Qt::Thursday, 4),
      observed(QDate(y, 12, 25)),
  };
  return !holidays.contains(date);
}

bool quoteOlderThanOneSession(const ResolvedPrice &price, const QDateTime &now) {
  if (!hasMarketTime(price))
    return true;
  QDate next = marketDate(price).addDays(1);
  while (!isTradingDay(next))
    next = next.addDays(1);
  return now >= QDateTime(next, QTime(16, 0), marketZone());
}

QString priceTimeText(const ResolvedPrice &price) {
  if (!hasMarketTime(price))
    return {};
  if (price.source == ResolvedPrice::Source::HistoryClose)
    return price.asOf.toUTC().date().toString(Qt::ISODate) + QStringLiteral(" (daily close)");
  return price.asOf.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

SummaryQuoteStatus summaryQuoteStatus(const Summary &summary, QuoteService &quotes, const QDateTime &now) {
  SummaryQuoteStatus out;
  std::optional<ResolvedPrice> newest;
  QStringList failures;
  QStringList older;
  QStringList unpriced;
  QSet<QString> seen;
  QSet<QString> seenManual;
  QStringList manual;

  for (const AccountValue &account : summary.accounts) {
    if (account.account.type != AccountType::Brokerage)
      continue;
    out.visible = true;
    for (const HoldingValue &h : account.holdings) {
      // Manual-price holdings are not quotes: they never set the time, never
      // count as stale, and are mentioned separately.
      if (h.position.manual || h.price.manual) {
        const QString key = h.position.securityId > 0 ? QStringLiteral("#%1").arg(h.position.securityId)
                                                      : h.position.label();
        if (!seenManual.contains(key)) {
          seenManual.insert(key);
          manual << h.position.label();
        }
        continue;
      }
      const QString symbol = h.position.symbol;
      if (seen.contains(symbol))
        continue;
      seen.insert(symbol);
      const QString failure = quotes.refreshFailure(symbol);
      if (!failure.isEmpty())
        failures << QStringLiteral("%1: %2").arg(symbol, failure);
      if (hasMarketTime(h.price)) {
        if (!newest || comparableTime(h.price) > comparableTime(*newest))
          newest = h.price;
        if (quoteOlderThanOneSession(h.price, now))
          older << symbol;
      } else {
        unpriced << symbol;
      }
    }
  }
  if (!out.visible)
    return out;

  QStringList reasons;
  if (newest) {
    out.text = QStringLiteral("Quotes as of %1").arg(priceTimeText(*newest));
    if (quoteOlderThanOneSession(*newest, now)) {
      out.stale = true;
      reasons << QStringLiteral("The newest quote is more than one trading session old.");
    }
  } else if (!manual.isEmpty() && failures.isEmpty() && unpriced.isEmpty()) {
    out.text = QStringLiteral("Manual prices only");
    reasons << QStringLiteral("Every open holding is priced by hand.");
  } else {
    // Brokerage accounts exist, but no holding has a market quote yet.
    out.text = QStringLiteral("No quotes yet");
    reasons << QStringLiteral("No market price is stored for any holding yet.");
  }
  if (!failures.isEmpty()) {
    if (newest) {
      out.stale = true;
      reasons << QStringLiteral("The last refresh failed. The last known prices are carried forward.");
    } else {
      reasons << QStringLiteral("The last refresh failed.");
    }
    reasons += failures;
  }
  if (!older.isEmpty() && newest && !quoteOlderThanOneSession(*newest, now))
    reasons << QStringLiteral("Older prices for %1; see the brokerage account.").arg(older.join(QStringLiteral(", ")));
  if (!unpriced.isEmpty() && newest)
    reasons << QStringLiteral("No market price for %1; see the brokerage account.").arg(unpriced.join(QStringLiteral(", ")));

  if (out.stale)
    out.text += QStringLiteral(" — stale");
  if (!manual.isEmpty())
    reasons << QStringLiteral("%1 manual %2 priced by hand, not included: %3")
                   .arg(manual.size())
                   .arg(manual.size() == 1 ? QStringLiteral("holding") : QStringLiteral("holdings"),
                        manual.join(QStringLiteral(", ")));
  if (reasons.isEmpty())
    reasons << QStringLiteral("Time of the newest market price for open holdings. Each brokerage account shows the price and time for each symbol.");

  // Provider errors are plain text; prevent Qt from reading them as rich text.
  QString tip = reasons.join(QLatin1Char('\n'));
  out.toolTip = QStringLiteral("<qt>%1</qt>").arg(tip.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
  return out;
}

} // namespace zledger
