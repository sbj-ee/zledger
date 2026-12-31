#pragma once

#include "Database.hpp"
#include "QuoteService.hpp"

namespace zledger {

struct Position {
  QString symbol;
  SharesE6 shares = 0;
  Cents costBasis = 0;                  // remaining cost of the open shares
  std::optional<PriceE4> earliestBuyPrice; // cost per share of the first buy
  qint64 securityId = 0;   // holding id (schema 4); 0 for legacy rows
  QString name;            // holding name
  bool manual = false;     // priced by hand; quote updates skip it
  std::optional<PriceE4> manualPrice;
  QDate manualPriceAsOf;

  // Ticker, or the name when the holding has no ticker.
  QString label() const { return symbol.isEmpty() ? name : symbol; }
};

struct HoldingValue {
  Position position;
  ResolvedPrice price;
  Cents marketValue = 0;
};

struct AccountValue {
  Account account;
  Cents value = 0;
  bool stale = false;       // any price carried forward / offline
  bool incomplete = false;  // a holding has no known price at all (never counted as $0 silently)
  QDateTime oldestPriceAsOf;
  QVector<HoldingValue> holdings;
  Cents cash = 0; // brokerage cash
};

struct Summary {
  QVector<AccountValue> accounts;
  // Net worth: bank and brokerage values, minus credit card amounts owed.
  Cents total = 0;
  Cents assets = 0;      // bank and brokerage values
  Cents liabilities = 0; // credit card amounts owed (positive when owed)
  bool hasCreditCards = false;
  bool stale = false;
  bool incomplete = false;
};

// Bank balance = starting balance + sum of entry amounts.
// Credit card amount owed = opening amount owed + sum of entry amounts
// (charges, fees and interest positive; payments and refunds negative).
Cents bankBalance(const Account &a, const QVector<BankEntry> &entries);
// Proposal: computed running balance after each entry, in entry order.
QVector<Cents> runningBalances(const Account &a, const QVector<BankEntry> &entries);

template <typename Entry>
QVector<Entry> entriesFromOpening(const Account &a, const QVector<Entry> &entries) {
  QVector<Entry> out;
  out.reserve(entries.size());
  for (const auto &e : entries)
    if (!beforeOpening(a, e.date))
      out.append(e);
  return out;
}

// Open positions from brokerage entries (average-cost basis).
QVector<Position> positions(const QVector<BrokerageEntry> &entries);
// Brokerage cash = starting balance + cash effect of each entry.
Cents brokerageCash(const Account &a, const QVector<BrokerageEntry> &entries);

class Valuator {
public:
  Valuator(Database &db, QuoteService &quotes) : m_db(db), m_quotes(quotes) {}
  AccountValue valueAccount(const Account &a, const QDateTime &now);
  Summary summary(const QDateTime &now = QDateTime::currentDateTimeUtc());

private:
  Database &m_db;
  QuoteService &m_quotes;
};

} // namespace zledger
