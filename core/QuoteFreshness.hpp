#pragma once

#include "Valuation.hpp"

namespace zledger {

// Display-only freshness. This does not change which price valuation uses.
//
// A trading session is a Monday-to-Friday day on which the US stock market is
// open, closing at 16:00 America/New_York. Weekends and regular NYSE holidays
// are skipped. A price is stale from the close of the first trading session
// after the price's own New York date: a Friday price stays fresh until Monday
// 16:00 New York time, and a Monday price stays fresh until Tuesday 16:00.
bool isTradingDay(QDate date);
bool quoteOlderThanOneSession(const ResolvedPrice &price, const QDateTime &now);

// Local date and time, or the date of a stored daily close.
QString priceTimeText(const ResolvedPrice &price);

struct SummaryQuoteStatus {
  bool visible = false; // only when some brokerage account has open holdings
  bool stale = false;
  QString text;
  QString toolTip;
};

SummaryQuoteStatus summaryQuoteStatus(const Summary &summary, QuoteService &quotes, const QDateTime &now);

} // namespace zledger
