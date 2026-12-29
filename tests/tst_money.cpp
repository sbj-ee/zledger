#include "Money.hpp"

#include <QtTest>

using namespace zledger;

class TstMoney : public QObject {
  Q_OBJECT
private slots:
  void parse() {
    QCOMPARE(parseCents(QStringLiteral("1234.56")).value(), 123456);
    QCOMPARE(parseCents(QStringLiteral("1,234.5")).value(), 123450);
    QCOMPARE(parseCents(QStringLiteral("$3.25")).value(), 325);
    QCOMPARE(parseCents(QStringLiteral("-12")).value(), -1200);
    QCOMPARE(parseCents(QStringLiteral("(3.25)")).value(), -325);
    QVERIFY(!parseCents(QStringLiteral("1.234")));
    QVERIFY(!parseCents(QStringLiteral("abc")));
    QVERIFY(!parseCents(QStringLiteral("")));
    QCOMPARE(parsePriceE4(QStringLiteral("361.9100")).value(), 3619100);
    QCOMPARE(parseSharesE6(QStringLiteral("0.123456")).value(), 123456);
  }

  void decimalTextRounds() {
    QCOMPARE(priceE4FromDecimalText(QStringLiteral("361.9100036621094")).value(), 3619100);
    QCOMPARE(priceE4FromDecimalText(QStringLiteral("0.00005")).value(), 1);
    QCOMPARE(priceE4FromDecimalText(QStringLiteral("12")).value(), 120000);
  }

  void format() {
    QCOMPARE(formatCents(123456), QStringLiteral("$1,234.56"));
    QCOMPARE(formatCents(-1200), QStringLiteral("-$12.00"));
    QCOMPARE(formatCents(5), QStringLiteral("$0.05"));
    QCOMPARE(formatPriceE4(3619100), QStringLiteral("361.91"));
    QCOMPARE(formatPriceE4(3619125), QStringLiteral("361.9125"));
    QCOMPARE(formatSharesE6(1500000), QStringLiteral("1.5"));
  }

  void marketValue() {
    // 10 shares at $361.91 = $3,619.10
    QCOMPARE(marketValueCents(10 * kSharesScale, 3619100), 361910);
    // fractional: 0.5 share at $10.01 = $5.005 -> $5.01 (half away from zero)
    QCOMPARE(marketValueCents(kSharesScale / 2, 100100), 501);
    // no floating point drift: 3 * 0.10
    QCOMPARE(marketValueCents(3 * kSharesScale, 1000), 30);
  }
};

QTEST_APPLESS_MAIN(TstMoney)
#include "tst_money.moc"
