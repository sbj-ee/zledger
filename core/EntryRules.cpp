#include "EntryRules.hpp"

namespace zledger {

QStringList brokerageTypes() {
  return {QStringLiteral("buy"),        QStringLiteral("sell"),         QStringLiteral("div"),
          QStringLiteral("interest"),   QStringLiteral("reinvest"),     QStringLiteral("split"),
          QStringLiteral("transfer_in"), QStringLiteral("transfer_out"), QStringLiteral("fee")};
}

bool isBrokerageType(const QString &type) { return brokerageTypes().contains(type); }

QString normalizeSymbol(const QString &symbol) { return symbol.trimmed().toUpper(); }

QString validateAccount(const QString &name, const QString &startingBalanceText, Cents *startingBalance) {
  if (name.trimmed().isEmpty())
    return QStringLiteral("Enter an account name.");
  if (name.trimmed().size() > 80)
    return QStringLiteral("Account names can be at most 80 characters.");
  const QString text = startingBalanceText.trimmed();
  if (text.isEmpty()) {
    if (startingBalance)
      *startingBalance = 0;
    return {};
  }
  const auto cents = parseCents(text);
  if (!cents)
    return QStringLiteral("Enter the starting balance in dollars and cents, for example 1250.00.");
  if (startingBalance)
    *startingBalance = *cents;
  return {};
}

QString validateDate(const QDate &date) {
  if (!date.isValid())
    return QStringLiteral("Enter a valid date.");
  if (date.year() < 1900 || date.year() > 2200)
    return QStringLiteral("Enter a date between 1900 and 2200.");
  return {};
}

QString validateBankAmount(const QString &text, Cents *amount) {
  if (text.trimmed().isEmpty())
    return QStringLiteral("Enter an amount.");
  const auto cents = parseCents(text);
  if (!cents)
    return QStringLiteral("Enter an amount in dollars and cents, for example -25.99 or 1,200.00.");
  if (amount)
    *amount = *cents;
  return {};
}

QString validateShares(const QString &text, SharesE6 *shares, bool required) {
  if (text.trimmed().isEmpty()) {
    if (required)
      return QStringLiteral("Enter the number of shares.");
    if (shares)
      *shares = 0;
    return {};
  }
  const auto value = parseSharesE6(text);
  if (!value)
    return QStringLiteral("Enter shares with at most 6 decimal places, for example 10 or 1.234567.");
  if (*value < 0)
    return QStringLiteral("Shares cannot be negative.");
  if (required && *value == 0)
    return QStringLiteral("Shares must be greater than zero.");
  if (shares)
    *shares = *value;
  return {};
}

QString validatePrice(const QString &text, std::optional<PriceE4> *price) {
  if (text.trimmed().isEmpty()) {
    if (price)
      price->reset();
    return {};
  }
  const auto value = parsePriceE4(text);
  if (!value)
    return QStringLiteral("Enter a price with at most 4 decimal places.");
  if (*value < 0)
    return QStringLiteral("Price cannot be negative.");
  if (price)
    *price = *value;
  return {};
}

QString validateOptionalCents(const QString &text, std::optional<Cents> *amount, const QString &field) {
  if (text.trimmed().isEmpty()) {
    if (amount)
      amount->reset();
    return {};
  }
  const auto cents = parseCents(text);
  if (!cents)
    return QStringLiteral("Enter %1 in dollars and cents, or leave it blank.").arg(field);
  if (amount)
    *amount = *cents;
  return {};
}

QString validateFees(const QString &text, Cents *fees) {
  if (text.trimmed().isEmpty()) {
    if (fees)
      *fees = 0;
    return {};
  }
  const auto cents = parseCents(text);
  if (!cents)
    return QStringLiteral("Enter fees in dollars and cents, or leave them blank.");
  if (*cents < 0)
    return QStringLiteral("Fees cannot be negative.");
  if (fees)
    *fees = *cents;
  return {};
}

QString validateTransferLink(const QString &text, std::optional<qint64> *transferId) {
  if (text.trimmed().isEmpty()) {
    if (transferId)
      transferId->reset();
    return {};
  }
  bool ok = false;
  const qint64 id = text.trimmed().toLongLong(&ok);
  if (!ok || id <= 0)
    return QStringLiteral("Enter a positive transfer number, or leave the link blank.");
  if (transferId)
    *transferId = id;
  return {};
}

} // namespace zledger
