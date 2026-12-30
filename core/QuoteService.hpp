#pragma once

#include "Database.hpp"
#include "QuoteProvider.hpp"

namespace zledger {

// A price chosen for valuation, with where it came from.
struct ResolvedPrice {
  enum class Source {
    Live,          // fresh quote from the provider
    CachedQuote,   // last stored quote (offline or refresh not due)
    HistoryClose,  // last stored daily close on or before the date
    CostBasis,     // no price ever stored: earliest buy's cost per share
    None,          // nothing known at all
    Manual         // price entered by hand for a manual-price holding
  };
  bool manual = false;   // the holding is priced by hand (even if no manual price yet)
  QDate manualAsOf;      // as-of date of the manual price
  Source source = Source::None;
  PriceE4 price = 0;
  QDateTime asOf;  // timestamp (quote) or date (close) the price is from
  bool stale = false;

  bool hasPrice() const { return source != Source::None && price > 0; }
};

struct RefreshReport {
  int quotesUpdated = 0;
  int quotesFailed = 0;
  int manualSkipped = 0; // manual-price holdings left alone
  int historyRowsStored = 0;
  int gapWindowsFetched = 0;
  QStringList errors;
};

// Owns the on-disk quote cache and daily history in SQLite, refreshes them
// through a QuoteProvider, and resolves prices with carry-forward so a
// missing quote never values a holding at zero.
//
// Mirrors EquityTracker's approach (yfinance -> price_history/current_prices)
// and its v1.4.2 fixes: forward-fill missing closes, and backfill mid-history
// gaps instead of only fetching from MAX(price_date) + 1.
class QuoteService {
public:
  static constexpr int kDefaultRefreshMinutes = 15;
  static constexpr int kMaxGapWindowsPerSymbol = 5;
  static constexpr int kGapRecheckDays = 7;

  QuoteService(Database &db, QuoteProvider &provider);

  int refreshIntervalMinutes();
  void setRefreshIntervalMinutes(int minutes);

  // Tickers held in any brokerage account (net shares != 0), excluding
  // manual-price holdings, which quote updates never request.
  QStringList heldSymbols();
  // Number of distinct open manual-price holdings (by holding id).
  int manualHoldingCount();
  // True when the ticker belongs to a manual-price holding.
  bool isManualTicker(const QString &ticker);
  // "N updated, M manual (skipped)", plus failures when there are any.
  static QString refreshSummaryText(int updated, int manualSkipped, int failed);

  // Refresh latest quotes and daily history (incremental + gap backfill) for
  // the given symbols. Failures leave the cached data untouched.
  RefreshReport refresh(const QStringList &symbols, const QDateTime &now = QDateTime::currentDateTimeUtc());

  // Price for symbol on a date (forward-filled from history), for history views.
  ResolvedPrice priceOn(const QString &symbol, QDate date);

  // Current price for the summary: latest quote if any, else latest close,
  // else the cost-basis fallback supplied by the caller (0 = none).
  // stale = the quote is older than the refresh interval, the last refresh
  // failed, or the price came from history or cost basis.
  ResolvedPrice currentPrice(const QString &symbol, const QDateTime &now,
                             std::optional<PriceE4> costBasisFallback = std::nullopt);

  // Stored history for a symbol, ascending.
  QVector<DailyClose> history(const QString &symbol);

  // Interior gaps: dates inside the symbol's stored range that at least one
  // other tracked symbol has but this symbol lacks. Returned as coalesced
  // [start, end] windows.
  QVector<QPair<QDate, QDate>> findGaps(const QString &symbol, const QStringList &peers);

  bool storeCloses(const QString &symbol, const QVector<DailyClose> &rows);
  bool storeQuote(const Quote &q, const QDateTime &fetchedAt);

  // Remembers the failure of the latest quote refresh for a symbol, across
  // locking and restarting. A successfully stored quote clears it.
  void recordRefreshFailure(const QString &symbol, const QString &error);
  QString refreshFailure(const QString &symbol);

  // Provider used by background fetches. Call fetchQuote only from one thread at a time.
  QuoteProvider &provider() { return m_provider; }

private:
  Database &m_db;
  QuoteProvider &m_provider;
};

} // namespace zledger
