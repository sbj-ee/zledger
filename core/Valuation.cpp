#include "Valuation.hpp"

#include <QHash>
#include <QTimeZone>

// 128-bit integers prevent overflow in intermediate fixed-point calculations.
// GCC and Clang support this extension; declare the alias once without warning.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
__extension__ typedef __int128 Int128;
#pragma GCC diagnostic pop

namespace zledger {

Cents bankBalance(const Account &a, const QVector<BankEntry> &entries) {
  Cents balance = a.startingBalance;
  for (const auto &e : entries)
    if (!beforeOpening(a, e.date))
      balance += e.amount;
  return balance;
}

QVector<Cents> runningBalances(const Account &a, const QVector<BankEntry> &entries) {
  QVector<Cents> out;
  Cents balance = a.startingBalance;
  for (const auto &e : entries) {
    if (!beforeOpening(a, e.date))
      balance += e.amount;
    out.append(balance);
  }
  return out;
}

namespace {

bool addsShares(const QString &t) {
  return t == QLatin1String("buy") || t == QLatin1String("reinvest") || t == QLatin1String("transfer_in");
}
bool removesShares(const QString &t) {
  return t == QLatin1String("sell") || t == QLatin1String("transfer_out");
}

} // namespace

QVector<Position> positions(const QVector<BrokerageEntry> &entries) {
  QHash<QString, Position> bySymbol;
  QStringList order;
  for (const auto &e : entries) {
    if (e.symbol.isEmpty() && e.securityId == 0)
      continue;
    // Key by holding id when known, so name-only holdings stay distinct.
    const QString key = e.securityId > 0 ? QStringLiteral("#%1").arg(e.securityId) : e.symbol;
    if (!bySymbol.contains(key)) {
      Position fresh;
      fresh.symbol = e.symbol;
      fresh.securityId = e.securityId;
      fresh.name = e.holdingName;
      fresh.manual = e.holdingManual;
      fresh.manualPrice = e.holdingManualPrice;
      fresh.manualPriceAsOf = e.holdingManualPriceAsOf;
      bySymbol.insert(key, fresh);
      order << key;
    }
    Position &p = bySymbol[key];
    if (addsShares(e.type)) {
      if (e.type == QLatin1String("buy") && !p.earliestBuyPrice && e.shares > 0) {
        // cost per share = cost basis / shares
        const Int128 per = static_cast<Int128>(e.costBasis) * kSharesScale * kPriceScale /
                             (static_cast<Int128>(e.shares) * 100);
        p.earliestBuyPrice = static_cast<PriceE4>(per);
      }
      p.shares += e.shares;
      p.costBasis += e.costBasis + e.fees;
    } else if (removesShares(e.type)) {
      if (p.shares > 0) {
        const SharesE6 sold = std::min(e.shares, p.shares);
        const Int128 removed = static_cast<Int128>(p.costBasis) * sold / p.shares;
        p.costBasis -= static_cast<Cents>(removed);
      }
      p.shares -= e.shares;
      if (p.shares <= 0) {
        p.shares = std::max<SharesE6>(p.shares, 0);
        p.costBasis = 0;
      }
    } else if (e.type == QLatin1String("split")) {
      // Proposal: shares holds the split ratio numerator in e6 (2:1 -> 2.0).
      if (e.shares > 0) {
        p.shares = static_cast<SharesE6>(static_cast<Int128>(p.shares) * e.shares / kSharesScale);
      }
    }
  }
  QVector<Position> out;
  for (const QString &s : order) {
    if (bySymbol[s].shares != 0)
      out.append(bySymbol[s]);
  }
  return out;
}

Cents brokerageCash(const Account &a, const QVector<BrokerageEntry> &entries) {
  Cents cash = a.startingBalance;
  for (const auto &e : entries) {
    if (beforeOpening(a, e.date))
      continue;
    if (e.cashAmount) { // proposal: explicit cash amount wins
      cash += *e.cashAmount;
      continue;
    }
    if (e.type == QLatin1String("buy") || e.type == QLatin1String("fee"))
      cash -= e.costBasis + e.fees;
    else if (e.type == QLatin1String("sell"))
      cash += e.costBasis - e.fees;
    else if (e.type == QLatin1String("div") || e.type == QLatin1String("interest"))
      cash += e.costBasis;
    // reinvest, split, transfer_in/out: no cash effect by default
  }
  return cash;
}

AccountValue Valuator::valueAccount(const Account &a, const QDateTime &now) {
  AccountValue v;
  v.account = a;
  if (usesBankEntries(a.type)) {
    // For a credit card, value is the amount owed.
    v.value = bankBalance(a, m_db.bankEntries(a.id));
    return v;
  }
  const auto entries = entriesFromOpening(a, m_db.brokerageEntries(a.id));
  v.cash = brokerageCash(a, entries);
  v.value = v.cash;
  for (const Position &p : positions(entries)) {
    HoldingValue h;
    h.position = p;
    if (p.manual) {
      // Priced by hand: never look at quotes, and never mark it stale.
      h.price.manual = true;
      h.price.manualAsOf = p.manualPriceAsOf;
      if (p.manualPrice && *p.manualPrice > 0) {
        h.price.source = ResolvedPrice::Source::Manual;
        h.price.price = *p.manualPrice;
        h.price.asOf = p.manualPriceAsOf.isValid()
                           ? QDateTime(p.manualPriceAsOf, QTime(0, 0), QTimeZone::utc())
                           : QDateTime();
      } else if (p.earliestBuyPrice && *p.earliestBuyPrice > 0) {
        h.price.source = ResolvedPrice::Source::CostBasis;
        h.price.price = *p.earliestBuyPrice;
      }
    } else {
      h.price = m_quotes.currentPrice(p.symbol, now, p.earliestBuyPrice);
    }
    if (h.price.hasPrice()) {
      h.marketValue = marketValueCents(p.shares, h.price.price);
      v.value += h.marketValue;
      if (h.price.stale) {
        v.stale = true;
        if (!v.oldestPriceAsOf.isValid() || (h.price.asOf.isValid() && h.price.asOf < v.oldestPriceAsOf))
          v.oldestPriceAsOf = h.price.asOf;
      }
    } else {
      // No price, no history and no cost basis: flag it rather than count $0.
      v.incomplete = true;
    }
    v.holdings.append(h);
  }
  return v;
}

Summary Valuator::summary(const QDateTime &now) {
  Summary s;
  for (const Account &a : m_db.accounts()) {
    AccountValue v = valueAccount(a, now);
    if (isCreditCard(v.account.type)) {
      s.hasCreditCards = true;
      s.liabilities += v.value;
      s.total -= v.value;
    } else {
      s.assets += v.value;
      s.total += v.value;
    }
    s.stale = s.stale || v.stale;
    s.incomplete = s.incomplete || v.incomplete;
    s.accounts.append(v);
  }
  return s;
}

} // namespace zledger
