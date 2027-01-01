#pragma once

// Explicit remote commands for server mode (0.10.0). When a Database has a
// LedgerWriter, every mutation is sent to the server as one API call that
// carries the row version the user saw (If-Match). The local in-memory copy
// is updated only by reloading the server's snapshot, never by applying the
// edit locally. Nothing is queued while the server is unreachable.
#include "Model.hpp"
#include "QuoteProvider.hpp"

#include <QDate>
#include <QDateTime>
#include <QString>
#include <QVector>

#include <optional>

namespace zledger {

class Database;

class LedgerWriter {
public:
  virtual ~LedgerWriter() = default;
  virtual std::optional<qint64> addAccount(const Account &a) = 0;
  virtual bool updateAccount(const Account &a) = 0;
  virtual bool deleteAccount(qint64 id) = 0;
  virtual bool moveAccount(qint64 id, int direction) = 0;
  virtual std::optional<qint64> addBankEntry(const BankEntry &e) = 0;
  virtual bool updateBankEntry(const BankEntry &e) = 0;
  virtual bool deleteBankEntry(qint64 id) = 0;
  virtual bool setBankEntryCleared(qint64 id, bool cleared) = 0;
  virtual bool setBankEntryFlags(qint64 id, bool cleared, bool reconciled) = 0;
  virtual std::optional<qint64> addBrokerageEntry(const BrokerageEntry &e) = 0;
  virtual bool updateBrokerageEntry(const BrokerageEntry &e) = 0;
  virtual bool deleteBrokerageEntry(qint64 id) = 0;
  virtual bool finishReconcile(qint64 accountId, QDate statementDate, Cents endingBalance,
                               const QVector<qint64> &entryIds) = 0;
  virtual bool updateSecurity(const Security &s) = 0;
  virtual bool setSetting(const QString &key, const QString &value) = 0;
  // A quote fetched by this client, posted to the server.
  virtual bool storeQuote(const QString &symbol, PriceE4 price, const QDateTime &quoteTime, const QString &source) = 0;
  // Daily closes fetched by this client, posted to the server.
  virtual bool storeCloses(const QString &symbol, const QVector<DailyClose> &rows) = 0;
  virtual QString lastError() const = 0;
};

} // namespace zledger
