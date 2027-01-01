#include "QuoteService.hpp"
#include "Valuation.hpp"

#include <QSet>
#include <QSqlQuery>
#include <QTimeZone>
#include <QVariant>

#include <algorithm>

namespace zledger {
namespace {

QDate isoDate(const QVariant &v) { return QDate::fromString(v.toString(), Qt::ISODate); }

QString failureKey(const QString &symbol) { return QStringLiteral("quote_refresh_failure:") + symbol; }

} // namespace

QuoteService::QuoteService(Database &db, QuoteProvider &provider) : m_db(db), m_provider(provider) {}

int QuoteService::refreshIntervalMinutes() {
  bool ok = false;
  const int v = m_db.setting(QStringLiteral("quote_refresh_minutes")).toInt(&ok);
  return ok && v > 0 ? v : kDefaultRefreshMinutes;
}

void QuoteService::setRefreshIntervalMinutes(int minutes) {
  m_db.setSetting(QStringLiteral("quote_refresh_minutes"), QString::number(std::max(1, minutes)));
}

QStringList QuoteService::heldSymbols() {
  QSet<QString> symbols;
  for (const Account &a : m_db.accounts()) {
    if (a.type != AccountType::Brokerage)
      continue;
    for (const Position &p : positions(entriesFromOpening(a, m_db.brokerageEntries(a.id)))) {
      if (p.manual || p.symbol.isEmpty())
        continue;
      symbols.insert(p.symbol);
    }
  }
  QStringList out(symbols.begin(), symbols.end());
  out.sort();
  return out;
}

int QuoteService::manualHoldingCount() {
  QSet<QString> ids;
  for (const Account &a : m_db.accounts()) {
    if (a.type != AccountType::Brokerage)
      continue;
    for (const Position &p : positions(entriesFromOpening(a, m_db.brokerageEntries(a.id)))) {
      if (p.manual)
        ids.insert(p.securityId > 0 ? QStringLiteral("#%1").arg(p.securityId) : p.symbol);
    }
  }
  return static_cast<int>(ids.size());
}

bool QuoteService::isManualTicker(const QString &ticker) {
  const QString t = ticker.trimmed().toUpper();
  if (t.isEmpty())
    return false;
  const auto s = m_db.securityByTicker(t);
  return s && s->isManual();
}

QString QuoteService::refreshSummaryText(int updated, int manualSkipped, int failed) {
  QString text = QStringLiteral("Quotes refreshed: %1 updated, %2 manual (skipped)").arg(updated).arg(manualSkipped);
  if (failed > 0)
    text += QStringLiteral(", %1 failed").arg(failed);
  return text;
}

bool QuoteService::storeQuote(const Quote &q, const QDateTime &fetchedAt) {
  if (m_db.ledgerWriter()) {
    if (q.price <= 0)
      return false;
    return m_db.ledgerWriter()->storeQuote(q.symbol, q.price, q.time, m_provider.name());
  }
  if (q.price <= 0)
    return false;
  QSqlQuery s(m_db.db());
  s.prepare(QStringLiteral(
      "INSERT INTO quotes (symbol, price_e4, quote_time, fetched_at, source) VALUES (?, ?, ?, ?, ?) "
      "ON CONFLICT(symbol) DO UPDATE SET price_e4 = excluded.price_e4, quote_time = excluded.quote_time, "
      "fetched_at = excluded.fetched_at, source = excluded.source"));
  s.addBindValue(q.symbol);
  s.addBindValue(q.price);
  s.addBindValue(q.time.toSecsSinceEpoch());
  s.addBindValue(fetchedAt.toSecsSinceEpoch());
  s.addBindValue(m_provider.name());
  if (!s.exec())
    return false;
  const QString key = failureKey(q.symbol);
  if (m_db.ledgerWriter()) {
    // Clear the shared failure note on the server; an empty value means none.
    if (!m_db.setting(key).isEmpty() && !m_db.setSetting(key, QString()))
      return false;
  } else if (!m_db.setting(key).isEmpty()) {
    QSqlQuery clear(m_db.db());
    clear.prepare(QStringLiteral("DELETE FROM settings WHERE key = ?"));
    clear.addBindValue(key);
    clear.exec();
  }
  return true;
}

void QuoteService::recordRefreshFailure(const QString &symbol, const QString &error) {
  const QString reason = error.trimmed().isEmpty() ? QStringLiteral("no quote received") : error.trimmed();
  const QString key = failureKey(symbol);
  if (m_db.setting(key) != reason)
    m_db.setSetting(key, reason);
}

QString QuoteService::refreshFailure(const QString &symbol) {
  return m_db.setting(failureKey(symbol));
}

bool QuoteService::storeCloses(const QString &symbol, const QVector<DailyClose> &rows) {
  if (m_db.ledgerWriter())
    return m_db.ledgerWriter()->storeCloses(symbol, rows);
  QSqlDatabase db = m_db.db();
  db.transaction();
  QSqlQuery s(db);
  s.prepare(QStringLiteral(
      "INSERT INTO price_history (symbol, price_date, close_e4) VALUES (?, ?, ?) "
      "ON CONFLICT(symbol, price_date) DO UPDATE SET close_e4 = excluded.close_e4"));
  for (const auto &r : rows) {
    if (r.close <= 0 || !r.date.isValid())
      continue; // never store a missing, zero or negative close
    s.bindValue(0, symbol);
    s.bindValue(1, r.date.toString(Qt::ISODate));
    s.bindValue(2, r.close);
    if (!s.exec()) {
      db.rollback();
      return false;
    }
  }
  return db.commit();
}

QVector<DailyClose> QuoteService::history(const QString &symbol) {
  QVector<DailyClose> out;
  QSqlQuery q(m_db.db());
  q.prepare(QStringLiteral("SELECT price_date, close_e4 FROM price_history WHERE symbol = ? ORDER BY price_date"));
  q.addBindValue(symbol);
  q.exec();
  while (q.next())
    out.append(DailyClose{isoDate(q.value(0)), q.value(1).toLongLong()});
  return out;
}

QVector<QPair<QDate, QDate>> QuoteService::findGaps(const QString &symbol, const QStringList &peers) {
  const auto own = history(symbol);
  QVector<QPair<QDate, QDate>> windows;
  if (own.size() < 2)
    return windows;
  QSet<QDate> have;
  for (const auto &r : own)
    have.insert(r.date);

  // Reference calendar: dates any peer has stored.
  QSet<QDate> reference;
  for (const QString &peer : peers) {
    if (peer == symbol)
      continue;
    for (const auto &r : history(peer))
      reference.insert(r.date);
  }
  QList<QDate> ref(reference.begin(), reference.end());
  std::sort(ref.begin(), ref.end());

  const QDate first = own.first().date;
  const QDate last = own.last().date;
  std::optional<QDate> openStart;
  QDate openEnd;
  for (const QDate d : ref) {
    if (d <= first || d >= last)
      continue;
    if (have.contains(d))
      continue;
    if (!openStart) {
      openStart = d;
    }
    openEnd = d;
    // Close the window when the next reference date is present for the symbol
    // (handled implicitly: consecutive missing reference dates merge).
    const auto idx = ref.indexOf(d);
    const bool nextMissing = idx + 1 < ref.size() && ref.at(idx + 1) < last && !have.contains(ref.at(idx + 1));
    if (!nextMissing) {
      windows.append({*openStart, openEnd});
      openStart.reset();
    }
  }
  return windows;
}

RefreshReport QuoteService::refresh(const QStringList &symbols, const QDateTime &now) {
  RefreshReport report;
  const QDate today = now.toUTC().date();

  for (const QString &symbol : symbols) {
    if (isManualTicker(symbol)) {
      ++report.manualSkipped;
      continue;
    }
    QString error;
    if (const auto q = m_provider.fetchQuote(symbol, &error)) {
      if (storeQuote(*q, now)) {
        ++report.quotesUpdated;
      } else {
        recordRefreshFailure(symbol, QStringLiteral("the quote could not be stored"));
      }
    } else {
      recordRefreshFailure(symbol, error);
      ++report.quotesFailed;
      report.errors << QStringLiteral("%1: %2").arg(symbol, error);
    }

    // Incremental history: from the day after the last stored date, or one
    // year back on first run (as EquityTracker does).
    const auto own = history(symbol);
    const QDate start = own.isEmpty() ? today.addYears(-1) : own.last().date.addDays(1);
    if (start <= today) {
      if (const auto rows = m_provider.fetchHistory(symbol, start, today, &error)) {
        if (storeCloses(symbol, *rows))
          report.historyRowsStored += static_cast<int>(rows->size());
      } else {
        report.errors << QStringLiteral("%1 history: %2").arg(symbol, error);
      }
    }
  }

  // Backfill mid-history gaps (EquityTracker v1.4.2): dates peers have but
  // this symbol lacks inside its own stored range.
  QStringList peers = symbols;
  for (const QString &held : heldSymbols()) {
    if (!peers.contains(held))
      peers << held;
  }
  for (const QString &symbol : symbols) {
    if (isManualTicker(symbol))
      continue;
    const auto windows = findGaps(symbol, peers);
    int fetched = 0;
    for (const auto &w : windows) {
      if (fetched >= kMaxGapWindowsPerSymbol)
        break;
      QSqlQuery c(m_db.db());
      c.prepare(QStringLiteral("SELECT checked_at FROM price_gap_checks WHERE symbol = ? AND gap_start = ? AND gap_end = ?"));
      c.addBindValue(symbol);
      c.addBindValue(w.first.toString(Qt::ISODate));
      c.addBindValue(w.second.toString(Qt::ISODate));
      if (c.exec() && c.next() &&
          now.toSecsSinceEpoch() - c.value(0).toLongLong() < qint64(kGapRecheckDays) * 86400)
        continue; // recently checked and still empty at the source
      ++fetched;
      QString error;
      const auto rows = m_provider.fetchHistory(symbol, w.first, w.second, &error);
      ++report.gapWindowsFetched;
      if (rows) {
        if (storeCloses(symbol, *rows))
          report.historyRowsStored += static_cast<int>(rows->size());
      } else {
        report.errors << QStringLiteral("%1 gap %2..%3: %4")
                             .arg(symbol, w.first.toString(Qt::ISODate), w.second.toString(Qt::ISODate), error);
      }
      QSqlQuery u(m_db.db());
      u.prepare(QStringLiteral(
          "INSERT INTO price_gap_checks (symbol, gap_start, gap_end, checked_at) VALUES (?, ?, ?, ?) "
          "ON CONFLICT(symbol, gap_start, gap_end) DO UPDATE SET checked_at = excluded.checked_at"));
      u.addBindValue(symbol);
      u.addBindValue(w.first.toString(Qt::ISODate));
      u.addBindValue(w.second.toString(Qt::ISODate));
      u.addBindValue(now.toSecsSinceEpoch());
      u.exec();
    }
  }
  return report;
}

ResolvedPrice QuoteService::priceOn(const QString &symbol, QDate date) {
  ResolvedPrice r;
  QSqlQuery q(m_db.db());
  // Forward-fill: the last valid close on or before the date.
  q.prepare(QStringLiteral("SELECT price_date, close_e4 FROM price_history WHERE symbol = ? AND price_date <= ? "
                           "AND close_e4 > 0 ORDER BY price_date DESC LIMIT 1"));
  q.addBindValue(symbol);
  q.addBindValue(date.toString(Qt::ISODate));
  if (q.exec() && q.next()) {
    r.source = ResolvedPrice::Source::HistoryClose;
    r.price = q.value(1).toLongLong();
    r.asOf = isoDate(q.value(0)).startOfDay(QTimeZone::utc());
    r.stale = isoDate(q.value(0)) != date;
  }
  return r;
}

ResolvedPrice QuoteService::currentPrice(const QString &symbol, const QDateTime &now,
                                         std::optional<PriceE4> costBasisFallback) {
  ResolvedPrice r;
  QSqlQuery q(m_db.db());
  q.prepare(QStringLiteral("SELECT price_e4, quote_time, fetched_at FROM quotes WHERE symbol = ? AND price_e4 > 0"));
  q.addBindValue(symbol);
  if (q.exec() && q.next()) {
    const QDateTime quoteTime = QDateTime::fromSecsSinceEpoch(q.value(1).toLongLong(), QTimeZone::utc());
    const QDateTime fetchedAt = QDateTime::fromSecsSinceEpoch(q.value(2).toLongLong(), QTimeZone::utc());
    r.price = q.value(0).toLongLong();
    r.asOf = quoteTime;
    const qint64 ageSecs = fetchedAt.secsTo(now);
    const bool old = ageSecs > qint64(refreshIntervalMinutes()) * 60;
    r.source = old ? ResolvedPrice::Source::CachedQuote : ResolvedPrice::Source::Live;
    r.stale = old;
    return r;
  }
  r = priceOn(symbol, now.toUTC().date());
  if (r.hasPrice()) {
    r.stale = true;
    return r;
  }
  if (costBasisFallback && *costBasisFallback > 0) {
    r.source = ResolvedPrice::Source::CostBasis;
    r.price = *costBasisFallback;
    r.stale = true;
    return r;
  }
  return ResolvedPrice{};
}

} // namespace zledger
