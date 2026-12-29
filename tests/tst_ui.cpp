#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "MainWindow.hpp"
#include "AuthDialogs.hpp"
#include "QuoteService.hpp"
#include "Theme.hpp"
#include "Editors.hpp"

#include <QCheckBox>
#include <QDateEdit>
#include <QDialog>
#include <QLineEdit>
#include <QTimer>

#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QImage>
#include <QHash>
#include <QLabel>
#include <QListWidget>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest>
#include <QSignalSpy>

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
    auto *bankHeader = bank->findChild<QLabel *>(QStringLiteral("accountHeader"));
    auto *brokHeader = brok->findChild<QLabel *>(QStringLiteral("accountHeader"));
    QVERIFY(bankHeader && brokHeader);
    QCOMPARE(bankHeader->property("accountType").toString(), QStringLiteral("bank"));
    QCOMPARE(brokHeader->property("accountType").toString(), QStringLiteral("brokerage"));
    QVERIFY(theme::accountAccent(true) != theme::accountAccent(false));
    QCOMPARE(w.summaryTable()->item(0, 1)->background().color(), QColor(QLatin1String(kBankColor)));
    QCOMPARE(w.summaryTable()->item(1, 1)->background().color(), QColor(QLatin1String(kBrokerageColor)));

    w.sidebar()->setCurrentRow(2);
    QCOMPARE(w.pages()->currentIndex(), 2);
    w.showSummary();
    QCOMPARE(w.pages()->currentIndex(), 0);
  }
  void amountInk_data() {
    QTest::addColumn<qint64>("amount");
    QTest::addColumn<QColor>("expected");
    QTest::newRow("negative") << qint64(-2599) << QColor("#a62922");
    QTest::newRow("positive") << qint64(2500) << QColor("#2b2721");
    QTest::newRow("zero") << qint64(0) << QColor("#2b2721");
  }

  void amountInk() {
    QFETCH(qint64, amount);
    QFETCH(QColor, expected);
    QCOMPARE(theme::ink(amount), expected);
    QVERIFY(theme::amountHtml(amount).contains(expected.name()));

    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0});
    BankEntry e;
    e.accountId = *id;
    e.date = QDate(2026, 3, 2);
    e.amount = amount;
    QVERIFY(db.addBankEntry(e));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto *summary = w.summaryTable();
    QCOMPARE(summary->item(0, 2)->foreground().color(), expected);
    auto *table = w.pages()->widget(1)->findChild<QTableWidget *>();
    QVERIFY(table);
    QCOMPARE(table->item(0, 4)->foreground().color(), expected);
    QCOMPARE(table->item(0, 9)->foreground().color(), expected); // running balance
    QCOMPARE(w.summaryTotal()->property("negative").toBool(), amount < 0);

    // The delegate itself draws the amount in the expected ink, even selected.
    summary->selectRow(0);
    QTest::qWait(20);
    const QImage img = summary->viewport()->grab().toImage();
    const QRect cell = summary->visualItemRect(summary->item(0, 2));
    int matches = 0;
    for (int y = cell.top(); y <= cell.bottom(); ++y)
      for (int x = cell.left() + 6; x < cell.right(); ++x)
        {
          // Account for font antialiasing: the pixel should blend the selected
          // background toward the expected ink.
          const QColor pixel = img.pixelColor(x, y);
          const QColor bg("#e6d9b8");
          const double dr = expected.red() - bg.red();
          const double dg = expected.green() - bg.green();
          const double blueDelta = expected.blue() - bg.blue();
          const double pr = pixel.red() - bg.red();
          const double pg = pixel.green() - bg.green();
          const double pb = pixel.blue() - bg.blue();
          const double coverage = (pr * dr + pg * dg + pb * blueDelta) / (dr * dr + dg * dg + blueDelta * blueDelta);
          const double er = pr - coverage * dr;
          const double eg = pg - coverage * dg;
          const double eb = pb - coverage * blueDelta;
          if (coverage >= 0.45 && coverage <= 1.05 && er * er + eg * eg + eb * eb <= 12 * 12)
            ++matches;
        }
    QVERIFY2(matches > 0, "amount was not painted in the expected ink");
  }

  void dialogsUseTheme() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    AuthManager auth(db);
    SetupDialog setup(auth);
    LoginDialog login(auth);
    for (QDialog *d : {static_cast<QDialog *>(&setup), static_cast<QDialog *>(&login)}) {
      QCOMPARE(d->styleSheet(), theme::styleSheet());
      QCOMPARE(d->palette().color(QPalette::Window), QColor("#f6efdc"));
    }
  }
  void moveUpAndDownReordersSummary() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    db.addAccount({0, QStringLiteral("Account A"), AccountType::Bank, 0, 0});
    db.addAccount({0, QStringLiteral("Account B"), AccountType::Brokerage, 0, 0});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto *up = w.findChild<QAction *>(QStringLiteral("moveUpAction"));
    auto *down = w.findChild<QAction *>(QStringLiteral("moveDownAction"));
    QVERIFY(up && down);
    w.summaryTable()->setCurrentCell(1, 0);
    QVERIFY(up->isEnabled());
    QVERIFY(!down->isEnabled());
    up->trigger();
    QCOMPARE(w.summaryTable()->item(0, 0)->text(), QStringLiteral("Account B"));
    QCOMPARE(w.sidebar()->item(1)->text(), QStringLiteral("Account B"));
    QCOMPARE(w.pages()->currentIndex(), 0);
    QVERIFY(down->isEnabled());
    down->trigger();
    QCOMPARE(w.summaryTable()->item(0, 0)->text(), QStringLiteral("Account A"));
  }
  void applicationIconHasAllSizes() {
    QIcon icon;
    const QList<int> sizes = {16, 24, 32, 48, 64, 128, 256, 512};
    for (const int size : sizes) {
      const QString path = QStringLiteral(":/zledger/icons/zledger-%1.png").arg(size);
      const QImage image(path);
      QVERIFY2(!image.isNull(), qPrintable(path));
      QCOMPARE(image.size(), QSize(size, size));
      QVERIFY(image.hasAlphaChannel());
      icon.addFile(path, QSize(size, size));
    }
    QApplication::setWindowIcon(icon);
    QCOMPARE(QApplication::windowIcon().availableSizes().size(), sizes.size());
    QWidget window;
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(!window.windowIcon().isNull());
  }

  void emptySummaryHint() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QVERIFY(w.emptyHint());
    QVERIFY(w.emptyHint()->isVisible());
    QCOMPARE(w.emptyHint()->text(), QStringLiteral("No accounts yet. Add one with Account > New Account"));
  }

  void keyboardAddFlowSavesAndStartsNext() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);

    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<BankEntryDialog *>(QApplication::activeModalWidget());
      QVERIFY(dialog);
      auto *date = dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"));
      QCOMPARE(date->date(), QDate::currentDate());
      auto *amount = dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"));
      auto *description = dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"));
      description->setText(QStringLiteral("Example deposit"));
      amount->setText(QStringLiteral("25.00"));
      QTest::keyClick(amount, Qt::Key_Return);
      QCOMPARE(db.bankEntries(*id).size(), 1);
      QCOMPARE(dialog->savedCount(), 1);
      QCOMPARE(amount->text(), QString());
      QCOMPARE(date->date(), QDate::currentDate());

      amount->setText(QStringLiteral("not money"));
      QTest::keyClick(amount, Qt::Key_Return);
      QCOMPARE(db.bankEntries(*id).size(), 1);
      auto *error = dialog->findChild<QLabel *>(QStringLiteral("editorError"));
      QVERIFY(error->isVisible());
      QVERIFY(!error->text().isEmpty());

      amount->setText(QStringLiteral("-4.00"));
      description->setText(QStringLiteral("Example payment"));
      QTest::keyClick(amount, Qt::Key_Return);
      QCOMPARE(db.bankEntries(*id).size(), 2);
      QTest::keyClick(dialog, Qt::Key_Escape);
    });
    w.newEntry();
    QCOMPARE(db.bankEntries(*id).size(), 2);
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(1, 9)->text(), formatCents(12100));
  }

  void inlineTogglePersists() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0});
    BankEntry e;
    e.accountId = *id;
    e.date = QDate(2026, 4, 6);
    e.amount = 100;
    QVERIFY(db.addBankEntry(e));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    table->item(0, 5)->setCheckState(Qt::Checked);
    QVERIFY(db.bankEntries(*id).first().cleared);
    QVERIFY(!db.bankEntries(*id).first().reconciled);
    table->item(0, 6)->setCheckState(Qt::Checked);
    QVERIFY(db.bankEntries(*id).first().reconciled);
  }

  void symbolSaveFetchesQuoteAndUpdatesSummary() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0});
    FakeQuoteProvider fake;
    fake.setQuote(QStringLiteral("ACME"), 250000, QDateTime::currentDateTimeUtc());
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);

    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<BrokerageEntryDialog *>(QApplication::activeModalWidget());
      QVERIFY(dialog);
      dialog->findChild<QLineEdit *>(QStringLiteral("entrySymbol"))->setText(QStringLiteral("acme"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryShares"))->setText(QStringLiteral("2"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryCost"))->setText(QStringLiteral("40.00"));
      QTest::keyClick(dialog->findChild<QLineEdit *>(QStringLiteral("entryShares")), Qt::Key_Return);
      QCOMPARE(db.brokerageEntries(*id).size(), 1);
      QCOMPARE(db.brokerageEntries(*id).first().symbol, QStringLiteral("ACME"));
      QTest::keyClick(dialog, Qt::Key_Escape);
    });
    w.newEntry();
    QSignalSpy spy(&w, &MainWindow::quoteFetchFinished);
    if (w.quoteFetchRunning() || spy.isEmpty())
      QVERIFY(spy.wait(5000) || !w.quoteFetchRunning());
    QTRY_COMPARE(w.summaryTable()->item(0, 2)->text(), formatCents(10000 - 4000 + 5000));
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(11000)));
  }
};

QTEST_MAIN(TstUi)
#include "tst_ui.moc"
