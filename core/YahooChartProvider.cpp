#include "YahooChartProvider.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>

namespace zledger {
namespace {

// Reads a JSON number as exact decimal text through its shortest round-trip
// representation, then converts to PriceE4 without floating-point rounding
// of our own.
std::optional<PriceE4> priceFromJson(const QJsonValue &v) {
  if (!v.isDouble())
    return std::nullopt;
  const double d = v.toDouble();
  const QString text = QString::number(d, 'f', 6);
  const auto p = priceE4FromDecimalText(text);
  if (!p || *p <= 0)
    return std::nullopt;
  return p;
}

std::optional<QJsonObject> chartResult(const QByteArray &json, QString *error) {
  QJsonParseError pe;
  const auto doc = QJsonDocument::fromJson(json, &pe);
  if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
    if (error)
      *error = QStringLiteral("invalid JSON from quote provider");
    return std::nullopt;
  }
  const QJsonObject chart = doc.object().value(QStringLiteral("chart")).toObject();
  const QJsonArray result = chart.value(QStringLiteral("result")).toArray();
  if (result.isEmpty() || !result.first().isObject()) {
    if (error) {
      const QString desc = chart.value(QStringLiteral("error")).toObject().value(QStringLiteral("description")).toString();
      *error = desc.isEmpty() ? QStringLiteral("no data from quote provider") : desc;
    }
    return std::nullopt;
  }
  return result.first().toObject();
}

} // namespace

YahooChartProvider::YahooChartProvider(int timeoutMs)
    : m_nam(new QNetworkAccessManager), m_timeoutMs(timeoutMs) {}

YahooChartProvider::~YahooChartProvider() { delete m_nam; }

void YahooChartProvider::cancel() {
  std::lock_guard<std::mutex> lock(m_cancelMutex);
  m_cancelled.store(true);
  if (m_activeLoop)
    QMetaObject::invokeMethod(m_activeLoop, "quit", Qt::QueuedConnection);
}

void YahooChartProvider::resetCancel() {
  std::lock_guard<std::mutex> lock(m_cancelMutex);
  m_cancelled.store(false);
}

std::optional<QByteArray> YahooChartProvider::get(const QString &url, QString *error) {
  {
    std::lock_guard<std::mutex> lock(m_cancelMutex);
    if (m_cancelled.load()) {
      if (error)
        *error = QStringLiteral("quote request canceled");
      return std::nullopt;
    }
  }
  QNetworkRequest req{QUrl(url)};
  req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Mozilla/5.0 (zledger)"));
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  // Create the manager on the calling thread so a background quote fetch
  // does not use a manager that belongs to the UI thread.
  QNetworkAccessManager nam;
  QNetworkReply *reply = nam.get(req);
  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
  QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
  {
    std::lock_guard<std::mutex> lock(m_cancelMutex);
    if (m_cancelled.load()) {
      reply->abort();
      reply->deleteLater();
      if (error)
        *error = QStringLiteral("quote request canceled");
      return std::nullopt;
    }
    m_activeLoop = &loop;
  }
  timer.start(m_timeoutMs);
  loop.exec();
  {
    std::lock_guard<std::mutex> lock(m_cancelMutex);
    m_activeLoop = nullptr;
  }
  std::optional<QByteArray> body;
  if (!reply->isFinished()) {
    reply->abort();
    if (error)
      *error = m_cancelled.load() ? QStringLiteral("quote request canceled")
                                  : QStringLiteral("quote request timed out");
  } else if (reply->error() != QNetworkReply::NoError) {
    // A 404 still carries a JSON error body worth parsing.
    const QByteArray data = reply->readAll();
    if (!data.isEmpty() && data.trimmed().startsWith('{'))
      body = data;
    else if (error)
      *error = reply->errorString();
  } else {
    body = reply->readAll();
  }
  reply->deleteLater();
  return body;
}

std::optional<Quote> YahooChartProvider::parseQuote(const QByteArray &json, const QString &symbol,
                                                   QString *error) {
  const auto result = chartResult(json, error);
  if (!result)
    return std::nullopt;
  const QJsonObject meta = result->value(QStringLiteral("meta")).toObject();
  auto price = priceFromJson(meta.value(QStringLiteral("regularMarketPrice")));
  QDateTime time;
  if (meta.value(QStringLiteral("regularMarketTime")).isDouble())
    time = QDateTime::fromSecsSinceEpoch(
        static_cast<qint64>(meta.value(QStringLiteral("regularMarketTime")).toDouble()), QTimeZone::utc());
  if (!price) {
    // Fall back to the last valid daily close in the response.
    const auto closes = parseHistory(json, nullptr);
    if (closes && !closes->isEmpty()) {
      price = closes->last().close;
      time = closes->last().date.startOfDay(QTimeZone::utc());
    }
  }
  if (!price) {
    if (error)
      *error = QStringLiteral("no valid price for %1").arg(symbol);
    return std::nullopt;
  }
  if (!time.isValid())
    time = QDateTime::currentDateTimeUtc();
  return Quote{symbol, *price, time};
}

std::optional<QVector<DailyClose>> YahooChartProvider::parseHistory(const QByteArray &json, QString *error) {
  const auto result = chartResult(json, error);
  if (!result)
    return std::nullopt;
  const QJsonObject meta = result->value(QStringLiteral("meta")).toObject();
  const int offset = meta.value(QStringLiteral("gmtoffset")).toInt(0);
  const QJsonArray stamps = result->value(QStringLiteral("timestamp")).toArray();
  const QJsonArray closes = result->value(QStringLiteral("indicators"))
                                .toObject()
                                .value(QStringLiteral("quote"))
                                .toArray();
  QVector<DailyClose> out;
  if (closes.isEmpty())
    return out;
  const QJsonArray closeArr = closes.first().toObject().value(QStringLiteral("close")).toArray();
  for (qsizetype i = 0; i < stamps.size() && i < closeArr.size(); ++i) {
    const auto close = priceFromJson(closeArr.at(i)); // null, 0 or negative -> skipped
    if (!close)
      continue;
    const qint64 ts = static_cast<qint64>(stamps.at(i).toDouble()) + offset;
    const QDate date = QDateTime::fromSecsSinceEpoch(ts, QTimeZone::utc()).date();
    if (!date.isValid())
      continue;
    // Replace a duplicate date, keeping the later bar.
    if (!out.isEmpty() && out.last().date == date)
      out.last().close = *close;
    else
      out.append(DailyClose{date, *close});
  }
  return out;
}

std::optional<Quote> YahooChartProvider::fetchQuote(const QString &symbol, QString *error) {
  const QString url = QStringLiteral("%1/v8/finance/chart/%2?interval=1d&range=5d")
                          .arg(m_baseUrl, QString::fromLatin1(QUrl::toPercentEncoding(symbol)));
  const auto body = get(url, error);
  if (!body)
    return std::nullopt;
  return parseQuote(*body, symbol, error);
}

std::optional<QVector<DailyClose>> YahooChartProvider::fetchHistory(const QString &symbol, QDate start,
                                                                   QDate end, QString *error) {
  const qint64 p1 = start.startOfDay(QTimeZone::utc()).toSecsSinceEpoch();
  const qint64 p2 = end.addDays(1).startOfDay(QTimeZone::utc()).toSecsSinceEpoch(); // end exclusive
  const QString url = QStringLiteral("%1/v8/finance/chart/%2?interval=1d&period1=%3&period2=%4")
                          .arg(m_baseUrl, QString::fromLatin1(QUrl::toPercentEncoding(symbol)))
                          .arg(p1)
                          .arg(p2);
  const auto body = get(url, error);
  if (!body)
    return std::nullopt;
  auto rows = parseHistory(*body, error);
  if (!rows)
    return rows;
  QVector<DailyClose> inRange;
  for (const auto &r : *rows) {
    if (r.date >= start && r.date <= end)
      inRange.append(r);
  }
  return inRange;
}

} // namespace zledger
