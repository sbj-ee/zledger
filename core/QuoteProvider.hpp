#pragma once

#include "Money.hpp"

#include <QDate>
#include <QDateTime>
#include <QString>
#include <QVector>
#include <optional>

namespace zledger {

struct Quote {
  QString symbol;
  PriceE4 price = 0;  // always > 0 when valid
  QDateTime time;     // provider's timestamp for the price (UTC)
};

struct DailyClose {
  QDate date;
  PriceE4 close = 0;  // always > 0
};

// Abstract quote source so providers can be swapped (Yahoo chart endpoint,
// a keyed provider, or the fake used by tests). Implementations must never
// return a missing, zero or negative price: report failure instead.
class QuoteProvider {
public:
  virtual ~QuoteProvider() = default;
  virtual QString name() const = 0;

  // Latest price for symbol. On failure returns nullopt and sets *error.
  virtual std::optional<Quote> fetchQuote(const QString &symbol, QString *error) = 0;

  // Daily closes for start..end inclusive, ascending. Invalid closes are
  // dropped. On failure returns nullopt and sets *error; an empty vector
  // means the provider has no data in that range.
  virtual std::optional<QVector<DailyClose>> fetchHistory(const QString &symbol, QDate start,
                                                          QDate end, QString *error) = 0;

  // Requests cancellation of an in-flight call from another thread. Call
  // resetCancel() once the worker thread has stopped before reusing the provider.
  virtual void cancel() {}
  virtual void resetCancel() {}
};

} // namespace zledger
