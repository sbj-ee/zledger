#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "MainWindow.hpp"
#include "AuthDialogs.hpp"
#include "QuoteService.hpp"
#include "Theme.hpp"
#include "Editors.hpp"

#include <QComboBox>
#include <QContextMenuEvent>
#include <QFile>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <functional>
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
#include <QHeaderView>
#include <QFocusEvent>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>

using namespace zledger;

namespace {
class CountingProvider : public QuoteProvider {
public:
  FakeQuoteProvider fake;
  QStringList requests() {
    QMutexLocker lock(&m_mutex);
    return m_requests;
  }
  QString name() const override { return QStringLiteral("counting"); }
  std::optional<Quote> fetchQuote(const QString &symbol, QString *error) override {
    {
      QMutexLocker lock(&m_mutex);
      m_requests << symbol;
    }
    return fake.fetchQuote(symbol, error);
  }
  std::optional<QVector<DailyClose>> fetchHistory(const QString &symbol, QDate start, QDate end,
                                                  QString *error) override {
    return fake.fetchHistory(symbol, start, end, error);
  }

private:
  QMutex m_mutex;
  QStringList m_requests;
};

template <typename F> bool waitUntil(F condition, int ms = 3000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition() && timer.elapsed() < ms)
    QTest::qWait(20);
  return condition();
}
} // namespace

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
  void symbolEntryFetchesBeforeSaving() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0});
    CountingProvider provider;
    const auto now = QDateTime::currentDateTimeUtc();
    provider.fake.setQuote(QStringLiteral("ACME"), 250000, now);
    QuoteService quotes(db, provider);
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("CACHED"), 100000, now}, now));
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("OFFLINE"), 120000, now.date().isValid() ? now.addDays(-2) : now},
                              now.addDays(-2)));
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);

    bool opened = false;
    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<BrokerageEntryDialog *>(QApplication::activeModalWidget());
      if (!dialog) {
        failure = QStringLiteral("dialog did not open");
        return;
      }
      opened = true;
      auto *symbol = dialog->findChild<QLineEdit *>(QStringLiteral("entrySymbol"));
      auto *shares = dialog->findChild<QLineEdit *>(QStringLiteral("entryShares"));
      auto enter = [&](const QString &text) {
        symbol->setFocus();
        QCoreApplication::processEvents();
        symbol->setText(text);
        shares->setFocus();
        QFocusEvent out(QEvent::FocusOut, Qt::TabFocusReason);
        QCoreApplication::sendEvent(symbol, &out);
      };

      enter(QStringLiteral("cached"));
      QTest::qWait(550);
      if (!provider.requests().isEmpty())
        failure = QStringLiteral("fresh cached quote was fetched again");

      enter(QStringLiteral("ac"));
      enter(QStringLiteral("acme"));
      if (failure.isEmpty() && !waitUntil([&] {
            return quotes.currentPrice(QStringLiteral("ACME"), QDateTime::currentDateTimeUtc()).hasPrice()
                   && !w.quoteFetchRunning();
          }))
        failure = QStringLiteral("symbol entry did not fetch a quote before saving");
      if (failure.isEmpty() && provider.requests() != QStringList{QStringLiteral("ACME")})
        failure = QStringLiteral("unexpected quote requests: %1").arg(provider.requests().join(','));
      if (failure.isEmpty() && !db.brokerageEntries(*id).isEmpty())
        failure = QStringLiteral("entry was saved before the test saved it");

      provider.fake.setOffline(true);
      enter(QStringLiteral("offline"));
      if (failure.isEmpty() && !waitUntil([&] {
            return provider.requests().contains(QStringLiteral("OFFLINE")) && !w.quoteFetchRunning();
          }))
        failure = QStringLiteral("stale quote was not refreshed");
      const auto offline = quotes.currentPrice(QStringLiteral("OFFLINE"), QDateTime::currentDateTimeUtc());
      if (failure.isEmpty() && (!offline.hasPrice() || offline.price != 120000 || !offline.stale))
        failure = QStringLiteral("offline fallback did not keep the cached price");
      provider.fake.setOffline(false);

      symbol->setText(QStringLiteral("acme"));
      shares->setText(QStringLiteral("2"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryCost"))->setText(QStringLiteral("40.00"));
      QTest::keyClick(shares, Qt::Key_Return);
      if (failure.isEmpty() && db.brokerageEntries(*id).size() != 1)
        failure = QStringLiteral("entry was not saved");
      dialog->reject();
    });
    w.newEntry();
    QVERIFY(opened);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QTRY_COMPARE(provider.requests().count(QStringLiteral("ACME")), 2);
    QTRY_VERIFY(!w.quoteFetchRunning());
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(11000)));
  }

  void registerColumnsShowFullDatesAndHeaders() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0});
    BankEntry e;
    e.accountId = *bank;
    e.date = QDate(2026, 12, 28);
    e.amount = 100;
    QVERIFY(db.addBankEntry(e));
    BrokerageEntry b;
    b.accountId = *brok;
    b.date = e.date;
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("ACME");
    b.shares = kSharesScale;
    QVERIFY(db.addBrokerageEntry(b));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    for (const qint64 id : {*bank, *brok}) {
      w.showAccount(id);
      auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>();
      QVERIFY(table);
      QVERIFY(table->columnWidth(0) >= table->fontMetrics().horizontalAdvance(QStringLiteral("2026-12-28")) + 10);
      for (int c = 0; c < table->columnCount(); ++c) {
        const QString label = table->horizontalHeaderItem(c)->text();
        QFont bold = theme::font();
        bold.setBold(true);
        QVERIFY2(table->columnWidth(c) >= QFontMetrics(bold).horizontalAdvance(label) + 10, qPrintable(label));
        QVERIFY(table->columnViewportPosition(c) + table->columnWidth(c) <= table->viewport()->width());
        if (auto *item = table->item(0, c))
          QVERIFY2(table->columnWidth(c) >= table->fontMetrics().horizontalAdvance(item->text()) + 10,
                   qPrintable(item->text()));
      }
    }
  }
  void editAccountWithEntriesRecalculatesAndPersists() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("ledger.sqlite"));
    const QString snapshot = dir.filePath(QStringLiteral("snapshot.sqlite"));
    const QString password = QStringLiteral("synthetic test password");
    Database db;
    QVERIFY(db.createEncrypted(path, password));
    db.finishCreation();
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1});
    QVERIFY(bank && brok);
    for (const Cents amount : {Cents(20000), Cents(-5000)}) {
      BankEntry e;
      e.accountId = *bank;
      e.date = QDate(2026, 3, 2);
      e.amount = amount;
      QVERIFY(db.addBankEntry(e));
    }
    BrokerageEntry b;
    b.accountId = *brok;
    b.date = QDate(2026, 3, 2);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("ACME");
    b.shares = kSharesScale;
    b.costBasis = 10000;
    b.pricePerShare = 1000000;
    QVERIFY(db.addBrokerageEntry(b));

    FakeQuoteProvider fake;
    {
      QuoteService quotes(db, fake);
      quotes.storeQuote(Quote{QStringLiteral("ACME"), 1000000, QDateTime::currentDateTimeUtc()},
                        QDateTime::currentDateTimeUtc());
      MainWindow w(db, quotes);
      w.show();
      QVERIFY(QTest::qWaitForWindowExposed(&w));

      auto change = [&](qint64 id, const QString &name, const QString &balance, const QString &expectedNote) {
        w.showAccount(id);
        QString failure;
        QTimer::singleShot(0, &w, [&] {
          auto *dialog = qobject_cast<AccountDialog *>(QApplication::activeModalWidget());
          if (!dialog) {
            failure = QStringLiteral("Edit Account dialog did not open");
            return;
          }
          auto *nameField = dialog->findChild<QLineEdit *>(QStringLiteral("accountName"));
          auto *balanceField = dialog->findChild<QLineEdit *>(QStringLiteral("startingBalance"));
          auto *type = dialog->findChild<QComboBox *>(QStringLiteral("accountType"));
          auto *note = dialog->findChild<QLabel *>(QStringLiteral("accountTypeNote"));
          if (!nameField->isEnabled() || nameField->isReadOnly() || !balanceField->isEnabled() ||
              balanceField->isReadOnly())
            failure = QStringLiteral("name or starting balance is not editable");
          else if (type->isEnabled() || !note || !note->isVisible() || note->text() != expectedNote)
            failure = QStringLiteral("type lock or explanation is missing");
          nameField->setText(name);
          balanceField->setText(balance);
          QTest::mouseClick(dialog->findChild<QPushButton *>(QStringLiteral("saveButton")), Qt::LeftButton);
          if (dialog->isVisible()) {
            failure += QStringLiteral(" save failed");
            dialog->reject();
          }
        });
        w.findChild<QAction *>(QStringLiteral("editAccountAction"))->trigger();
        return failure;
      };

      QString failure = change(*bank, QStringLiteral("Renamed Checking"), QStringLiteral("2000.00"),
                               QStringLiteral("Type can't change while this account has 2 entries."));
      QVERIFY2(failure.isEmpty(), qPrintable(failure));
      auto *bankTable = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
      QVERIFY(bankTable);
      QCOMPARE(bankTable->item(0, 9)->text(), formatCents(220000));
      QCOMPARE(bankTable->item(1, 9)->text(), formatCents(215000));
      QCOMPARE(w.summaryTable()->item(0, 0)->text(), QStringLiteral("Renamed Checking"));
      QCOMPARE(w.summaryTable()->item(0, 2)->text(), formatCents(215000));
      QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(265000)));

      failure = change(*brok, QStringLiteral("Renamed Brokerage"), QStringLiteral("-50.00"),
                       QStringLiteral("Type can't change while this account has 1 entry."));
      QVERIFY2(failure.isEmpty(), qPrintable(failure));
      auto *brokTable = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("brokerageEntries"));
      QVERIFY(brokTable);
      QCOMPARE(brokTable->item(0, 10)->text(), formatCents(-15000));
      QCOMPARE(w.summaryTable()->item(1, 0)->text(), QStringLiteral("Renamed Brokerage"));
      QCOMPARE(w.summaryTable()->item(1, 2)->text(), formatCents(-5000));
      QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(210000)));

      // Copy the file before closing to verify that saving the dialog persisted the change.
      QVERIFY(QFile::copy(path, snapshot));
    }
    db.close();

    Database reopened;
    QVERIFY(reopened.unlockEncrypted(snapshot, password));
    QVERIFY(reopened.isEncrypted());
    const auto savedBank = reopened.account(*bank);
    const auto savedBrok = reopened.account(*brok);
    QVERIFY(savedBank && savedBrok);
    QCOMPARE(savedBank->name, QStringLiteral("Renamed Checking"));
    QCOMPARE(savedBank->startingBalance, Cents(200000));
    QCOMPARE(savedBank->type, AccountType::Bank);
    QCOMPARE(savedBrok->name, QStringLiteral("Renamed Brokerage"));
    QCOMPARE(savedBrok->startingBalance, Cents(-5000));
    QFile file(snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(!file.readAll().contains("Renamed Checking"));
  }

  void emptyAccountTypeRemainsEditable() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Empty Account"), AccountType::Bank, 0, 0});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);
    bool opened = false, enabled = false, noteHidden = false;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<AccountDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      opened = true;
      enabled = dialog->findChild<QComboBox *>(QStringLiteral("accountType"))->isEnabled();
      noteHidden = !dialog->findChild<QLabel *>(QStringLiteral("accountTypeNote"))->isVisible();
      dialog->reject();
    });
    w.editAccount();
    QVERIFY(opened);
    QVERIFY(enabled);
    QVERIFY(noteHidden);
  }

  void editAccountEntryPoints_data() {
    QTest::addColumn<QString>("method");
    for (const char *method : {"menu", "shortcut", "sidebar context", "summary context", "double-click",
                               "bank button", "brokerage button", "sidebar delete", "summary delete"})
      QTest::newRow(method) << QString::fromLatin1(method);
  }

  void editAccountEntryPoints() {
    QFETCH(QString, method);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 5000, 1});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));

    auto *editAction = w.findChild<QAction *>(QStringLiteral("editAccountAction"));
    QVERIFY(editAction);
    QCOMPARE(editAction->shortcut(), QKeySequence(QStringLiteral("Ctrl+E")));
    bool inAccountMenu = false;
    for (auto *menu : w.findChildren<QMenu *>()) {
      if (menu->title() == QLatin1String("&Account"))
        inAccountMenu = menu->actions().contains(editAction);
    }
    QVERIFY(inAccountMenu);
    int shortcutUses = 0;
    for (auto *action : w.findChildren<QAction *>()) {
      if (action->shortcuts().contains(QKeySequence(QStringLiteral("Ctrl+E"))))
        ++shortcutUses;
    }
    QCOMPARE(shortcutUses, 1);

    const bool useBank = method == QLatin1String("bank button");
    const qint64 target = useBank ? *bank : *brok;
    const bool deleting = method.endsWith(QLatin1String("delete"));
    bool opened = false;
    QString openedName, failure, modalTitle, modalText;
    bool modalIsMessageBox = false;
    QStringList contextItems;

    auto inspectDialog = [&] {
      QWidget *modal = QApplication::activeModalWidget();
      if (!modal) {
        failure = QStringLiteral("dialog did not open");
        return;
      }
      opened = true;
      modalTitle = modal->windowTitle();
      if (auto *box = qobject_cast<QMessageBox *>(modal)) {
        modalIsMessageBox = true;
        modalText = box->text();
      }
      if (auto *dialog = qobject_cast<AccountDialog *>(modal)) {
        openedName = dialog->findChild<QLineEdit *>(QStringLiteral("accountName"))->text();
        dialog->reject();
      } else if (auto *other = qobject_cast<QDialog *>(modal)) {
        other->reject();
      }
    };

    const bool context = method.contains(QLatin1String("context")) || deleting;
    if (context) {
      w.showAccount(*bank); // The context target must not depend on the current page.
      if (method.startsWith(QLatin1String("summary")))
        w.showSummary();
      QTimer::singleShot(0, &w, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) {
          failure = QStringLiteral("context menu did not open");
          return;
        }
        for (auto *a : menu->actions())
          contextItems << a->text();
        auto *chosen = menu->findChild<QAction *>(deleting ? QStringLiteral("contextDeleteAccountAction")
                                                           : QStringLiteral("contextEditAccountAction"));
        if (!chosen) {
          failure = QStringLiteral("context action missing");
          menu->close();
          return;
        }
        QTimer::singleShot(0, &w, inspectDialog);
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(chosen).center());
      });
    } else {
      QTimer::singleShot(0, &w, inspectDialog);
    }

    if (method == QLatin1String("menu")) {
      w.showAccount(target);
      editAction->trigger();
    } else if (method == QLatin1String("shortcut")) {
      // Setting up the selection happens synchronously; the queued check still runs afterward.
      w.showAccount(target);
      QTest::keyClick(&w, Qt::Key_E, Qt::ControlModifier);
    } else if (method.startsWith(QLatin1String("sidebar"))) {
      const QPoint pos = w.sidebar()->visualItemRect(w.sidebar()->item(2)).center();
      QContextMenuEvent event(QContextMenuEvent::Mouse, pos, w.sidebar()->viewport()->mapToGlobal(pos));
      QCoreApplication::sendEvent(w.sidebar()->viewport(), &event);
    } else if (method.startsWith(QLatin1String("summary"))) {
      const QPoint pos = w.summaryTable()->visualItemRect(w.summaryTable()->item(1, 0)).center();
      QContextMenuEvent event(QContextMenuEvent::Mouse, pos, w.summaryTable()->viewport()->mapToGlobal(pos));
      QCoreApplication::sendEvent(w.summaryTable()->viewport(), &event);
    } else if (method == QLatin1String("double-click")) {
      w.showSummary();
      auto *table = w.summaryTable();
      const QPoint pos = table->visualItemRect(table->item(1, 2)).center();
      QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, pos);
      QTest::mouseDClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, pos);
    } else {
      w.showAccount(target);
      auto *button = w.pages()->currentWidget()->findChild<QPushButton *>(QStringLiteral("editAccountButton"));
      QVERIFY(button);
      QVERIFY(button->isVisible());
      QCOMPARE(button->text(), QStringLiteral("Edit Account…"));
      QTest::mouseClick(button, Qt::LeftButton);
    }
    QTest::qWait(50);

    QVERIFY2(opened, qPrintable(failure));
    if (context)
      QCOMPARE(contextItems, (QStringList{QStringLiteral("Edit Account…"), QStringLiteral("Delete Account…")}));
    if (deleting) {
      // macOS ignores QMessageBox window titles, so identify the confirmation by its text.
      QVERIFY(modalIsMessageBox);
      QVERIFY2(modalText.startsWith(QStringLiteral("Delete the account ")), qPrintable(modalText));
      QCOMPARE(db.accounts().size(), 2);
    } else {
      QCOMPARE(modalTitle, QStringLiteral("Edit Account"));
      QCOMPARE(openedName, db.account(target)->name);
    }
    if (method == QLatin1String("double-click")) {
      QCOMPARE(w.pages()->currentIndex(), 0);
      QCOMPARE(w.summaryTable()->editTriggers(), QAbstractItemView::NoEditTriggers);
      auto *hint = w.pages()->widget(0)->findChild<QLabel *>(QStringLiteral("summaryHint"));
      QVERIFY(hint);
      QCOMPARE(hint->text(),
               QStringLiteral("Values are read-only. Double-click an account to edit its settings."));
    }
  }

};

QTEST_MAIN(TstUi)
#include "tst_ui.moc"
