#include "Money.hpp"

#include <QRegularExpression>

#include <limits>

// 128-bit integers prevent overflow in intermediate fixed-point calculations.
// GCC and Clang support this extension; declare the alias once without warning.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
__extension__ typedef __int128 Int128;
#pragma GCC diagnostic pop

namespace zledger {
namespace {

// Parses a signed decimal into an integer scaled by 10^maxDecimals. Extra
// fractional digits are rejected unless allowExtra is set, in which case they
// are rounded half away from zero.
std::optional<qint64> parseScaled(QString text, int maxDecimals, bool allowExtra) {
  text = text.trimmed();
  text.remove(QLatin1Char(','));
  text.remove(QLatin1Char('$'));
  text = text.trimmed();
  if (text.isEmpty())
    return std::nullopt;

  bool negative = false;
  if (text.startsWith(QLatin1Char('-')) || text.startsWith(QLatin1Char('+'))) {
    negative = text.startsWith(QLatin1Char('-'));
    text.remove(0, 1);
  }
  if (text.startsWith(QLatin1Char('(')) && text.endsWith(QLatin1Char(')'))) {
    negative = true; // accounting notation
    text = text.mid(1, text.size() - 2);
  }

  static const QRegularExpression re(QStringLiteral("^(\\d*)(?:\\.(\\d*))?$"));
  const auto m = re.match(text);
  if (!m.hasMatch())
    return std::nullopt;
  const QString whole = m.captured(1);
  QString frac = m.captured(2);
  if (whole.isEmpty() && frac.isEmpty())
    return std::nullopt;
  if (frac.size() > maxDecimals && !allowExtra)
    return std::nullopt;

  bool roundUp = false;
  if (frac.size() > maxDecimals) {
    roundUp = frac.at(maxDecimals) >= QLatin1Char('5');
    frac.truncate(maxDecimals);
  }
  while (frac.size() < maxDecimals)
    frac.append(QLatin1Char('0'));

  qint64 scale = 1;
  for (int i = 0; i < maxDecimals; ++i)
    scale *= 10;
  bool ok = true;
  const qint64 w = whole.isEmpty() ? 0 : whole.toLongLong(&ok);
  if (!ok)
    return std::nullopt;
  const qint64 f = frac.isEmpty() ? 0 : frac.toLongLong(&ok);
  if (!ok)
    return std::nullopt;
  if (w > (std::numeric_limits<qint64>::max() - scale) / scale)
    return std::nullopt;
  qint64 value = w * scale + f;
  if (roundUp)
    value += 1;
  return negative ? -value : value;
}

QString groupThousands(QString digits) {
  for (int i = digits.size() - 3; i > 0; i -= 3)
    digits.insert(i, QLatin1Char(','));
  return digits;
}

QString formatScaled(qint64 value, int decimals, int minDecimals) {
  const bool negative = value < 0;
  const quint64 magnitude = negative ? quint64(-(value + 1)) + 1 : quint64(value);
  quint64 scale = 1;
  for (int i = 0; i < decimals; ++i)
    scale *= 10;
  const QString whole = groupThousands(QString::number(magnitude / scale));
  QString frac = QString::number(magnitude % scale).rightJustified(decimals, QLatin1Char('0'));
  while (frac.size() > minDecimals && frac.endsWith(QLatin1Char('0')))
    frac.chop(1);
  QString out = whole;
  if (!frac.isEmpty())
    out += QLatin1Char('.') + frac;
  return negative ? QLatin1Char('-') + out : out;
}

} // namespace

std::optional<Cents> parseCents(const QString &text) { return parseScaled(text, 2, false); }
std::optional<PriceE4> parsePriceE4(const QString &text) { return parseScaled(text, 4, false); }
std::optional<SharesE6> parseSharesE6(const QString &text) { return parseScaled(text, 6, false); }
std::optional<PriceE4> priceE4FromDecimalText(const QString &text) {
  if (text.contains(QLatin1Char('e')) || text.contains(QLatin1Char('E')))
    return std::nullopt;
  return parseScaled(text, 4, true);
}

QString formatCents(Cents cents) {
  const bool negative = cents < 0;
  const QString body = formatScaled(negative ? -(cents + 1) + 1 : cents, 2, 2);
  return (negative ? QStringLiteral("-$") : QStringLiteral("$")) + body;
}

QString formatPriceE4(PriceE4 price) { return formatScaled(price, 4, 2); }

QString formatSharesE6(SharesE6 shares) { return formatScaled(shares, 6, 0); }

Cents marketValueCents(SharesE6 shares, PriceE4 price) {
  // cents = shares/1e6 * price/1e4 * 100 = shares * price / 1e8
  const Int128 product = static_cast<Int128>(shares) * static_cast<Int128>(price);
  const Int128 divisor = 100000000;
  const bool negative = product < 0;
  const Int128 magnitude = negative ? -product : product;
  Int128 cents = magnitude / divisor;
  if ((magnitude % divisor) * 2 >= divisor)
    cents += 1;
  return static_cast<Cents>(negative ? -cents : cents);
}

} // namespace zledger
