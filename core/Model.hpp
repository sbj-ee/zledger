#pragma once

#include "Money.hpp"

#include <QDate>
#include <QDateTime>
#include <QString>
#include <optional>

namespace zledger {

enum class AccountType { Bank, Brokerage };

inline QString accountTypeName(AccountType t) {
  return t == AccountType::Bank ? QStringLiteral("bank") : QStringLiteral("brokerage");
}

struct Account {
  qint64 id = 0;
  QString name;
  AccountType type = AccountType::Bank;
  Cents startingBalance = 0;
  int sortOrder = 0;
  QDate openingDate; // statement balance date; entries on or after it count
};

inline bool beforeOpening(const Account &a, QDate date) {
  return a.openingDate.isValid() && date.isValid() && date < a.openingDate;
}

// Bank register row (Stephen's sketch): date, type, number, description,
// amount, cleared/reconciled, notes. category and transferId are proposals.
struct BankEntry {
  qint64 id = 0;
  qint64 accountId = 0;
  QDate date;
  QString type;
  QString number;
  QString description;
  Cents amount = 0; // signed: deposits positive, payments negative
  bool cleared = false;
  bool reconciled = false;
  QString notes;
  QString category;             // proposal
  std::optional<qint64> transferId; // proposal: linked transfer
};

// Brokerage row (Stephen's sketch): date, type (buy/sell/div), description,
// symbol, shares, cost basis, notes. pricePerShare, fees and cashAmount are
// proposals, as are the extra types.
struct BrokerageEntry {
  qint64 id = 0;
  qint64 accountId = 0;
  QDate date;
  QString type; // buy, sell, div (+ proposed: interest, reinvest, split, transfer_in, transfer_out, fee)
  QString description;
  QString symbol;
  SharesE6 shares = 0;
  Cents costBasis = 0;
  QString notes;
  std::optional<PriceE4> pricePerShare; // proposal
  Cents fees = 0;                       // proposal
  std::optional<Cents> cashAmount;      // proposal
};

// One finished bank reconcile (schema 3).
struct ReconcileRecord {
  qint64 id = 0;
  qint64 accountId = 0;
  QDate statementDate;
  Cents endingBalance = 0;
  QDateTime finishedAt; // UTC
};

} // namespace zledger
