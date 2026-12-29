#include "FakeQuoteProvider.hpp"

#include <algorithm>

namespace zledger {

void FakeQuoteProvider::setQuote(const QString &symbol, PriceE4 price, const QDateTime &time) {
  m_quotes.insert(symbol, Quote{symbol, price, time});
}

void FakeQuoteProvider::setClose(const QString &symbol, QDate date, PriceE4 close) {
  auto &rows = m_history[symbol];
  for (auto &r : rows) {
    if (r.date == date) {
      r.close = close;
      return;
    }
  }
  rows.append(DailyClose{date, close});
  std::sort(rows.begin(), rows.end(), [](const DailyClose &a, const DailyClose &b) { return a.date < b.date; });
}

std::optional<Quote> FakeQuoteProvider::fetchQuote(const QString &symbol, QString *error) {
  if (m_offline) {
    if (error)
      *error = QStringLiteral("offline");
    return std::nullopt;
  }
  const auto it = m_quotes.constFind(symbol);
  if (it == m_quotes.constEnd() || it->price <= 0) {
    if (error)
      *error = QStringLiteral("no quote for %1").arg(symbol);
    return std::nullopt;
  }
  return *it;
}

std::optional<QVector<DailyClose>> FakeQuoteProvider::fetchHistory(const QString &symbol, QDate start,
                                                                   QDate end, QString *error) {
  m_requests.append(HistoryRequest{symbol, start, end});
  if (m_offline) {
    if (error)
      *error = QStringLiteral("offline");
    return std::nullopt;
  }
  QVector<DailyClose> out;
  for (const auto &r : m_history.value(symbol)) {
    if (r.date >= start && r.date <= end && r.close > 0)
      out.append(r);
  }
  return out;
}

} // namespace zledger
