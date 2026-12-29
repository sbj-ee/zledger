#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "MainWindow.hpp"
#include "QuoteService.hpp"

#include <QLabel>
#include <QListWidget>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest>

using namespace zledger;

class TstUi : public QObject {
  Q_OBJECT
private slots:
  void summaryIsReadOnlyAndAccountColorsDiffer() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bankId = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0});
    db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1});
    BankEntry e;
    e.accountId = *bankId;
    e.date = QDate(2026, 3, 2);
    e.description = QStringLiteral("Example deposit");
    e.amount = 2500;
    db.addBankEntry(e);

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    QCOMPARE(w.pages()->count(), 3);
    QCOMPARE(w.pages()->currentIndex(), 0);
    QCOMPARE(w.summaryTable()->rowCount(), 2);
    QCOMPARE(w.summaryTable()->editTriggers(), QAbstractItemView::NoEditTriggers);
    for (int r = 0; r < w.summaryTable()->rowCount(); ++r) {
      for (int c = 0; c < w.summaryTable()->columnCount(); ++c)
        QVERIFY(!(w.summaryTable()->item(r, c)->flags() & Qt::ItemIsEditable));
    }
    QCOMPARE(w.summaryTable()->item(0, 2)->text(), QStringLiteral("$1,025.00"));
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = $1,525.00"));

    auto *bank = w.pages()->widget(1);
    auto *brok = w.pages()->widget(2);
    QCOMPARE(bank->objectName(), QStringLiteral("bankPage"));
    QCOMPARE(brok->objectName(), QStringLiteral("brokeragePage"));
    QVERIFY(bank->styleSheet() != brok->styleSheet());
    QVERIFY(bank->styleSheet().contains(QLatin1String(kBankColor)));
    QVERIFY(brok->styleSheet().contains(QLatin1String(kBrokerageColor)));

    w.sidebar()->setCurrentRow(2);
    QCOMPARE(w.pages()->currentIndex(), 2);
    w.showSummary();
    QCOMPARE(w.pages()->currentIndex(), 0);
  }
};

QTEST_MAIN(TstUi)
#include "tst_ui.moc"
