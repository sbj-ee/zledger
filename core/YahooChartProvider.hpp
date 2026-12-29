#pragma once

#include "QuoteProvider.hpp"

#include <atomic>
#include <mutex>

class QEventLoop;
class QNetworkAccessManager;

namespace zledger {

// Yahoo Finance chart endpoint, the same keyless source EquityTracker uses
// through yfinance (yfinance's Ticker.history() calls
// https://query2.finance.yahoo.com/v8/finance/chart/{symbol}). It is
// unofficial and undocumented: Yahoo's terms restrict automated access, and
// yfinance itself describes the API as intended for personal use only.
//
// Requests are synchronous with a timeout; QuoteService runs refreshes off
// the UI thread.
class YahooChartProvider : public QuoteProvider {
public:
  explicit YahooChartProvider(int timeoutMs = 15000);
  ~YahooChartProvider() override;

  QString name() const override { return QStringLiteral("yahoo-chart"); }
  void setBaseUrl(const QString &base) { m_baseUrl = base; }

  std::optional<Quote> fetchQuote(const QString &symbol, QString *error) override;
  std::optional<QVector<DailyClose>> fetchHistory(const QString &symbol, QDate start, QDate end,
                                                  QString *error) override;
  void cancel() override;
  void resetCancel() override;

  // Parsers, exposed for tests with recorded fixtures (no network).
  static std::optional<Quote> parseQuote(const QByteArray &json, const QString &symbol, QString *error);
  static std::optional<QVector<DailyClose>> parseHistory(const QByteArray &json, QString *error);

private:
  std::optional<QByteArray> get(const QString &url, QString *error);

  QNetworkAccessManager *m_nam;
  QString m_baseUrl = QStringLiteral("https://query2.finance.yahoo.com");
  int m_timeoutMs;
  std::mutex m_cancelMutex;
  std::atomic_bool m_cancelled{false};
  QEventLoop *m_activeLoop = nullptr;
};

} // namespace zledger
