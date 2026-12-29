#pragma once

#include "QuoteProvider.hpp"

#include <QHash>

namespace zledger {

// In-memory provider for tests and offline demos. Records every history
// request so tests can check which ranges were fetched.
class FakeQuoteProvider : public QuoteProvider {
public:
  struct HistoryRequest {
    QString symbol;
    QDate start;
    QDate end;
  };

  QString name() const override { return QStringLiteral("fake"); }

  void setQuote(const QString &symbol, PriceE4 price, const QDateTime &time);
  void setClose(const QString &symbol, QDate date, PriceE4 close);
  void setOffline(bool offline) { m_offline = offline; }

  std::optional<Quote> fetchQuote(const QString &symbol, QString *error) override;
  std::optional<QVector<DailyClose>> fetchHistory(const QString &symbol, QDate start, QDate end,
                                                  QString *error) override;

  const QVector<HistoryRequest> &historyRequests() const { return m_requests; }
  void clearHistoryRequests() { m_requests.clear(); }

private:
  bool m_offline = false;
  QHash<QString, Quote> m_quotes;
  QHash<QString, QVector<DailyClose>> m_history;
  QVector<HistoryRequest> m_requests;
};

} // namespace zledger
