#pragma once

#include "Model.hpp"

#include <QString>
#include <QStringList>

namespace zledger {

// Brokerage types adopted for 0.2.0: buy, sell, div, plus interest, reinvest,
// split, transfer_in, transfer_out and fee.
QStringList brokerageTypes();
bool isBrokerageType(const QString &type);

// Normalizes a ticker: trimmed and upper case.
QString normalizeSymbol(const QString &symbol);

// Empty when valid. Otherwise a short message suitable for an inline error.
QString validateAccount(const QString &name, const QString &startingBalanceText, Cents *startingBalance);
QString validateDate(const QDate &date);
QString validateBankAmount(const QString &text, Cents *amount);
QString validateShares(const QString &text, SharesE6 *shares, bool required);
QString validatePrice(const QString &text, std::optional<PriceE4> *price);
QString validateOptionalCents(const QString &text, std::optional<Cents> *amount, const QString &field);
QString validateFees(const QString &text, Cents *fees);
QString validateTransferLink(const QString &text, std::optional<qint64> *transferId);

} // namespace zledger
