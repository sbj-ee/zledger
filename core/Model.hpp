#pragma once

#include "Money.hpp"

#include <QDate>
#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>

namespace zledger {

enum class AccountType { Bank, Brokerage, CreditCard };

// Credit card entries are stored in bank_entries (same cleared/reconciled
// flags, transfer link and history). Their amount is the change in the amount
// owed: charges, fees and interest are positive; payments and refunds are
// negative.

inline QString accountTypeName(AccountType t) {
  switch (t) {
  case AccountType::Brokerage:
    return QStringLiteral("brokerage");
  case AccountType::CreditCard:
    return QStringLiteral("credit_card");
  case AccountType::Bank:
    break;
  }
  return QStringLiteral("bank");
}

inline AccountType accountTypeFromName(const QString &name) {
  if (name == QLatin1String("brokerage"))
    return AccountType::Brokerage;
  if (name == QLatin1String("credit_card"))
    return AccountType::CreditCard;
  return AccountType::Bank;
}

// Display name: "Bank", "Brokerage", "Credit Card".
inline QString accountTypeLabel(AccountType t) {
  switch (t) {
  case AccountType::Brokerage:
    return QStringLiteral("Brokerage");
  case AccountType::CreditCard:
    return QStringLiteral("Credit Card");
  case AccountType::Bank:
    break;
  }
  return QStringLiteral("Bank");
}

// Bank and credit card accounts keep their entries in bank_entries.
inline bool usesBankEntries(AccountType t) { return t != AccountType::Brokerage; }
inline bool isCreditCard(AccountType t) { return t == AccountType::CreditCard; }

// Credit card entry kinds, stored in BankEntry::type.
inline QStringList creditCardKinds() {
  return {QStringLiteral("charge"), QStringLiteral("payment"), QStringLiteral("refund"), QStringLiteral("fee")};
}
inline bool isCreditCardKind(const QString &kind) { return creditCardKinds().contains(kind); }
// Charges, fees and interest increase the amount owed; payments and refunds decrease it.
inline bool creditCardKindIncreasesOwed(const QString &kind) {
  return kind == QLatin1String("charge") || kind == QLatin1String("fee");
}
inline QString creditCardKindLabel(const QString &kind) {
  if (kind == QLatin1String("charge"))
    return QStringLiteral("Charge");
  if (kind == QLatin1String("payment"))
    return QStringLiteral("Payment");
  if (kind == QLatin1String("refund"))
    return QStringLiteral("Refund");
  if (kind == QLatin1String("fee"))
    return QStringLiteral("Fee/Interest");
  return kind;
}

// "Owed $1,234.56" for a positive amount owed, "Credit $12.34" when the card
// has been overpaid (negative amount owed), and "$0.00" when nothing is owed.
inline QString formatOwed(Cents owed) {
  if (owed > 0)
    return QStringLiteral("Owed ") + formatCents(owed);
  if (owed < 0)
    return QStringLiteral("Credit ") + formatCents(-owed);
  return formatCents(0);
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
  // Schema 4: the holding (security) this entry belongs to, keyed by id.
  // 0 when the entry has no holding (for example a fee without a symbol).
  qint64 securityId = 0;
  QString holdingName; // the holding's name; shown when it has no ticker
  bool holdingManual = false;
  std::optional<PriceE4> holdingManualPrice;
  QDate holdingManualPriceAsOf;
};

// A brokerage holding (schema 4). Identified by id, never by ticker: the
// ticker is optional, and a holding without one is always priced by hand.
struct Security {
  qint64 id = 0;
  QString ticker; // empty = no ticker
  QString name;
  bool manualPrice = false;             // skip quote updates; price entered by hand
  std::optional<PriceE4> manualPriceValue; // price per share, 1e-4
  QDate manualPriceAsOf;                // date the manual price was entered for

  bool hasTicker() const { return !ticker.isEmpty(); }
  // Ticker, or the name when the holding has no ticker.
  QString label() const { return ticker.isEmpty() ? name : ticker; }
  bool isManual() const { return manualPrice || ticker.isEmpty(); }
};

// One finished bank reconcile (schema 3).
struct ReconcileRecord {
  qint64 id = 0;
  qint64 accountId = 0;
  QDate statementDate;
  Cents endingBalance = 0;
  QDateTime finishedAt; // UTC
};

enum class EntryKind { Bank, Brokerage };

// One row of the entry edit history (schema 5): the prior values of an entry
// before it was edited or deleted. History rows are only ever appended.
struct EntryHistoryRecord {
  qint64 id = 0;
  qint64 entryId = 0;
  qint64 accountId = 0;
  QString accountName; // the account's name when the change was made
  EntryKind kind = EntryKind::Bank;
  bool deleted = false; // false = edit, true = delete
  QDateTime changedAt;  // UTC
  QJsonObject snapshot; // the full prior row; money as integer cents, prices e4, shares e6
  QString device;       // schema 7: device that made the change; empty if unknown
};

} // namespace zledger
