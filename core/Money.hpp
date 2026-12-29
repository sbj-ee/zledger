#pragma once

#include <QString>
#include <QtGlobal>
#include <optional>

// Fixed-point money. Nothing in zledger stores money or prices as floating
// point: amounts are integer cents, prices integer ten-thousandths of a
// currency unit (1e-4, matching EquityTracker's 4-decimal closes), and share
// quantities integer millionths of a share (1e-6) so fractional shares work.
namespace zledger {

using Cents = qint64;
using PriceE4 = qint64;   // price * 10^4
using SharesE6 = qint64;  // shares * 10^6

inline constexpr PriceE4 kPriceScale = 10000;
inline constexpr SharesE6 kSharesScale = 1000000;

// Parses "1234.56", "-12", "1,234.5", "$3.25", "(3.25)" into cents. Rejects
// more than two decimals and anything that does not fit in qint64.
std::optional<Cents> parseCents(const QString &text);
// Parses a price with up to 4 decimals into PriceE4.
std::optional<PriceE4> parsePriceE4(const QString &text);
// Parses a share quantity with up to 6 decimals into SharesE6.
std::optional<SharesE6> parseSharesE6(const QString &text);

// Converts decimal text such as "361.9100036621094" (a JSON number written
// out) to PriceE4, rounding half away from zero at the 4th decimal.
std::optional<PriceE4> priceE4FromDecimalText(const QString &text);

// "$1,234.56" / "-$12.00".
QString formatCents(Cents cents);
QString formatPriceE4(PriceE4 price);
QString formatSharesE6(SharesE6 shares);

// shares * price, rounded half away from zero to cents. Uses 128-bit
// intermediates, so realistic ledgers cannot overflow.
Cents marketValueCents(SharesE6 shares, PriceE4 price);

} // namespace zledger
