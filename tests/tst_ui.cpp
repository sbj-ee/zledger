#include <QFontDatabase>
#include <QVBoxLayout>
#include <QRawFont>
#include <QTextLayout>
#include <QGlyphRun>
#include "Database.hpp"
#include "QuoteFreshness.hpp"
#include "Valuation.hpp"
#include "FakeQuoteProvider.hpp"
#include "MainWindow.hpp"
#include "AuthDialogs.hpp"
#include "QuoteService.hpp"
#include "Theme.hpp"
#include "Editors.hpp"
#include "Backup.hpp"
#include "BackupDialogs.hpp"
#include "Auth.hpp"

#include <QSqlQuery>
#include <QComboBox>
#include <QGroupBox>
#include <QContextMenuEvent>
#include <QFile>
#include <QMenu>
#include <QPainter>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <functional>
#include <memory>
#include <QCheckBox>
#include <QDateEdit>
#include <QDialog>
#include <QLineEdit>
#include <QTimer>

#include <QAction>
#include <QToolBar>
#include <QMenuBar>
#include <QFontMetrics>
#include <QScrollBar>
#include <QDir>
#include <QFontInfo>
#include <QSettings>
#include <QTimeZone>
#include <QApplication>
#include <QIcon>
#include <QImage>
#include <QHash>
#include <QLabel>
#include <QListWidget>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableWidget>
#include <QtTest>
#include <QSignalSpy>
#include <QHeaderView>
#include <QFocusEvent>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QFileInfo>
#include <QUrl>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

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


namespace scrolltest {
struct Fixture {
  Database db;
  CountingProvider provider;
  std::unique_ptr<QuoteService> quotes;
  std::unique_ptr<MainWindow> window;
  qint64 account = 0;
  qint64 other = 0;
  bool bank = true;
  QDate start = QDate(2026, 1, 1);

  qint64 add(qint64 accountId, QDate date, const QString &description) {
    if (db.account(accountId)->type == AccountType::Bank) {
      BankEntry e;
      e.accountId = accountId;
      e.date = date;
      e.description = description;
      e.amount = 100;
      return db.addBankEntry(e).value_or(0);
    }
    BrokerageEntry e;
    e.accountId = accountId;
    e.date = date;
    e.type = QStringLiteral("interest");
    e.description = description;
    e.cashAmount = 100;
    return db.addBrokerageEntry(e).value_or(0);
  }

  bool init(bool useBank, int preOpening = 0, bool allPreOpening = false, bool showFirst = true) {
    bank = useBank;
    if (!db.open(QStringLiteral(":memory:")))
      return false;
    const AccountType type = bank ? AccountType::Bank : AccountType::Brokerage;
    const QDate opening = allPreOpening ? start.addDays(400) : start.addDays(preOpening);
    account = db.addAccount({0, QStringLiteral("Sample Account"), type, 100000, 0, opening}).value_or(0);
    other = db.addAccount({0, QStringLiteral("Other Account"), type, 50000, 1, start}).value_or(0);
    if (!account || !other)
      return false;
    db.db().transaction();
    for (int i = 0; i < 300; ++i)
      if (!add(account, start.addDays(i), QStringLiteral("Sample entry %1").arg(i)))
        return false;
    for (int i = 0; i < 100; ++i)
      if (!add(other, start.addDays(i), QStringLiteral("Other entry %1").arg(i)))
        return false;
    db.db().commit();
    quotes = std::make_unique<QuoteService>(db, provider);
    window = std::make_unique<MainWindow>(db, *quotes);
    window->resize(1200, 700);
    if (showFirst) {
      window->show();
      return QTest::qWaitForWindowExposed(window.get());
    }
    return true;
  }

  QTableWidget *table() const {
    return window->pages()->currentWidget()->findChild<QTableWidget *>(
        bank ? QStringLiteral("bankEntries") : QStringLiteral("brokerageEntries"));
  }

  // Fill the real add or edit dialog and save.
  bool saveDialog(bool adding, QDate date, const QString &description, bool cancel = false) {
    bool done = false;
    QTimer::singleShot(0, window.get(), [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      if (cancel) {
        dialog->reject();
        done = true;
        return;
      }
      auto *picker = dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"));
      auto *desc = dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"));
      if (!picker || !desc) {
        dialog->reject();
        return;
      }
      picker->setDate(date);
      desc->setText(description);
      if (adding) {
        if (bank) {
          dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->setText(QStringLiteral("12.34"));
        } else {
          dialog->findChild<QLineEdit *>(QStringLiteral("entrySymbol"))->setText(QStringLiteral("ACME"));
          dialog->findChild<QLineEdit *>(QStringLiteral("entryShares"))->setText(QStringLiteral("1"));
          dialog->findChild<QLineEdit *>(QStringLiteral("entryCost"))->setText(QStringLiteral("12.34"));
        }
      }
      const auto before = bank ? db.bankEntries(account).size() : db.brokerageEntries(account).size();
      QTest::keyClick(desc, Qt::Key_Return);
      if (adding) {
        const auto after = bank ? db.bankEntries(account).size() : db.brokerageEntries(account).size();
        done = after == before + 1;
        dialog->reject();
      } else {
        const auto bankRows = db.bankEntries(account);
        const auto brokerRows = db.brokerageEntries(account);
        for (const auto &e : bankRows)
          done = done || (e.description == description && e.date == date);
        for (const auto &e : brokerRows)
          done = done || (e.description == description && e.date == date);
        if (!done)
          dialog->reject();
      }
    });
    if (adding)
      window->newEntry();
    else
      window->editEntry();
    QTest::qWait(20);
    return done;
  }
};

QString selectedDescription(QTableWidget *t) {
  if (!t || t->currentRow() < 0 || t->selectionModel()->selectedRows().size() != 1)
    return {};
  const int row = t->currentRow();
  if (t->selectionModel()->selectedRows().first().row() != row)
    return {};
  return t->item(row, t->objectName() == QLatin1String("bankEntries") ? 3 : 2)->text();
}

bool rowVisible(QTableWidget *t, int row, int column = 0) {
  if (!t || row < 0 || row >= t->rowCount())
    return false;
  const QRect rect = t->visualItemRect(t->item(row, column));
  return !rect.isEmpty() && t->viewport()->rect().contains(rect);
}

void settle() {
  QApplication::processEvents();
  QTest::qWait(20);
}
} // namespace scrolltest

namespace registertest {
void sendRightClick(QTableWidget *table, const QPoint &pos) {
  QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
  QCoreApplication::sendEvent(table->viewport(), &event);
}

QPushButton *button(QDialog *dialog, const QString &text) {
  for (auto *b : dialog->findChildren<QPushButton *>()) {
    QString label = b->text();
    label.remove(QLatin1Char('&'));
    if (label == text)
      return b;
  }
  return nullptr;
}
} // namespace registertest

namespace cardtest {
QTableWidget *table(MainWindow &w) {
  return w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("creditCardEntries"));
}

bool hasLabel(QWidget *w, const QString &text) {
  for (auto *label : w->findChildren<QLabel *>())
    if (label->text() == text)
      return true;
  return false;
}

QString tableText(QTableWidget *t) {
  QStringList out;
  for (int r = 0; t && r < t->rowCount(); ++r)
    out << t->item(r, 2)->text();
  return out.join(QLatin1Char('\n'));
}

void shoot(QWidget *w, const QString &name, QString &failure) {
  const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
  if (shots.isEmpty())
    return;
  QDir().mkpath(shots);
  scrolltest::settle();
  if (!w->grab().save(shots + QLatin1Char('/') + name))
    failure = QStringLiteral("could not save ") + name;
}
} // namespace cardtest

class TstUi : public QObject {
  Q_OBJECT
private slots:
  void summaryIsReadOnlyAndAccountColorsDiffer() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bankId = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)});
    db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1, QDate(2000, 1, 1)});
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
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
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
    QCOMPARE(table->item(1, 4)->foreground().color(), expected);
    QCOMPARE(table->item(1, 8)->foreground().color(), expected); // running balance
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
    db.addAccount({0, QStringLiteral("Account A"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    db.addAccount({0, QStringLiteral("Account B"), AccountType::Brokerage, 0, 0, QDate(2000, 1, 1)});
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
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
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
    QCOMPARE(table->rowCount(), 3);
    QCOMPARE(table->item(2, 8)->text(), formatCents(12100));
  }

  void registerShowsClearedReconciledMarker() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
    for (int i = 0; i < 3; ++i) {
      BankEntry e;
      e.accountId = *id;
      e.date = QDate(2026, 4, 6 + i);
      e.amount = 100;
      e.cleared = i >= 1;
      e.reconciled = i == 2;
      QVERIFY(db.addBankEntry(e));
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(*id);
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    QCOMPARE(table->columnCount(), 9);
    QCOMPARE(table->horizontalHeaderItem(5)->text(), QStringLiteral("C"));
    QCOMPARE(table->item(1, 5)->text(), QString());
    QCOMPARE(table->item(2, 5)->text(), QStringLiteral("c"));
    QCOMPARE(table->item(3, 5)->text(), QStringLiteral("R"));
    for (int r = 1; r < 4; ++r)
      QVERIFY(!(table->item(r, 5)->flags() & Qt::ItemIsUserCheckable));
  }

  void symbolSaveFetchesQuoteAndUpdatesSummary() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0, QDate(2000, 1, 1)});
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
    const auto id = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0, QDate(2000, 1, 1)});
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
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 10000, 0, QDate(2000, 1, 1)});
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
        if (auto *item = table->item(1, c))
          QVERIFY2(table->columnWidth(c) >= table->fontMetrics().horizontalAdvance(item->text()) + 10,
                   qPrintable(item->text()));
        if (auto *opening = table->item(0, c)) {
          int available = 0;
          for (int k = c; k < c + table->columnSpan(0, c); ++k)
            available += table->columnWidth(k);
          QFont font = opening->font();
          QVERIFY2(opening->text().isEmpty() || available >= QFontMetrics(font).horizontalAdvance(opening->text()) + 10,
                   qPrintable(opening->text()));
        }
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
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1, QDate(2000, 1, 1)});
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
      QCOMPARE(bankTable->item(1, 8)->text(), formatCents(220000));
      QCOMPARE(bankTable->item(2, 8)->text(), formatCents(215000));
      QCOMPARE(w.summaryTable()->item(0, 0)->text(), QStringLiteral("Renamed Checking"));
      QCOMPARE(w.summaryTable()->item(0, 2)->text(), formatCents(215000));
      QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(265000)));

      failure = change(*brok, QStringLiteral("Renamed Brokerage"), QStringLiteral("-50.00"),
                       QStringLiteral("Type can't change while this account has 1 entry."));
      QVERIFY2(failure.isEmpty(), qPrintable(failure));
      auto *brokTable = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("brokerageEntries"));
      QVERIFY(brokTable);
      QCOMPARE(brokTable->item(1, 10)->text(), formatCents(-15000));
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
    const auto id = db.addAccount({0, QStringLiteral("Empty Account"), AccountType::Bank, 0, 0, QDate(2000, 1, 1)});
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
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, QDate(2000, 1, 1)});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 5000, 1, QDate(2000, 1, 1)});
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

  void summaryShowsOneQuoteLine() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2000, 1, 1)});
    const auto broker = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 100000, 1, QDate(2000, 1, 1)});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    auto *table = w.summaryTable();
    QCOMPARE(table->columnCount(), 3);
    QStringList headers;
    for (int c = 0; c < table->columnCount(); ++c)
      headers << table->horizontalHeaderItem(c)->text();
    QCOMPARE(headers, (QStringList{QStringLiteral("Account"), QStringLiteral("Type"), QStringLiteral("Value")}));
    // Brokerage account, no holdings: muted "No quotes yet".
    QVERIFY(w.summaryQuoteLine()->isVisible());
    QCOMPARE(w.summaryQuoteLine()->text(), QStringLiteral("No quotes yet"));
    QVERIFY(!w.summaryQuoteLine()->property("stale").toBool());

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime quoteTime = QDateTime::fromSecsSinceEpoch(now.toSecsSinceEpoch(), QTimeZone::utc());
    for (const QString &symbol : {QStringLiteral("ACME"), QStringLiteral("BETA")}) {
      BrokerageEntry e;
      e.accountId = *broker;
      e.date = QDate(2026, 3, 2);
      e.type = QStringLiteral("buy");
      e.description = QStringLiteral("Example purchase");
      e.symbol = symbol;
      e.shares = 2 * kSharesScale;
      e.costBasis = 20000;
      e.pricePerShare = 1000000;
      QVERIFY(db.addBrokerageEntry(e));
    }
    fake.setQuote(QStringLiteral("ACME"), 1125000, quoteTime);
    fake.setQuote(QStringLiteral("BETA"), 950000, quoteTime);
    QCOMPARE(quotes.refresh({QStringLiteral("ACME"), QStringLiteral("BETA")}, now).quotesUpdated, 2);
    w.refresh();

    auto *line = w.summaryQuoteLine();
    QVERIFY(line->isVisible());
    const QString timeText = quoteTime.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    QCOMPARE(line->text(), QStringLiteral("Quotes as of %1").arg(timeText));
    QVERIFY(!line->property("stale").toBool());

    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    const QList<QPair<theme::FontSize, QString>> sizes = {
        {theme::FontSize::Small, QStringLiteral("small")},
        {theme::FontSize::Medium, QStringLiteral("medium")},
        {theme::FontSize::Large, QStringLiteral("large")}};
    if (!shots.isEmpty()) {
      QDir().mkpath(shots);
      for (const auto &size : sizes) {
        const QString name = QStringLiteral("fontSize") + size.second.left(1).toUpper() + size.second.mid(1);
        auto *action = w.findChild<QAction *>(name);
        QVERIFY(action);
        action->trigger();
        if (size.first == theme::FontSize::Large)
          w.resize(1920, 1000);
        else
          w.resize(1440, 800);
        w.sidebar()->setCurrentRow(0);
        QTest::qWait(30);
        QVERIFY(w.grab().save(shots + QStringLiteral("/summary-") + size.second + QStringLiteral(".png")));
      }
      w.findChild<QAction *>(QStringLiteral("fontSizeMedium"))->trigger();
      w.resize(1440, 800);
      w.sidebar()->setCurrentRow(2);
      QTest::qWait(30);
      QVERIFY(w.grab().save(shots + QStringLiteral("/brokerage-medium.png")));
      w.sidebar()->setCurrentRow(0);
    }

    // Each brokerage account keeps the price and freshness of every symbol.
    w.sidebar()->setCurrentRow(2);
    auto *holdings = w.pages()->currentWidget()->findChild<QLabel *>(QStringLiteral("holdingsSummary"));
    QVERIFY(holdings);
    QVERIFY(holdings->text().contains(QStringLiteral("ACME:")));
    QVERIFY(holdings->text().contains(QStringLiteral("BETA:")));
    QVERIFY(holdings->text().contains(formatPriceE4(1125000)));
    QVERIFY(holdings->text().contains(QStringLiteral("as of %1, fresh").arg(timeText)));
    w.sidebar()->setCurrentRow(0);

    const QString total = w.summaryTotal()->text();
    fake.setOffline(true);
    QSignalSpy spy(&w, &MainWindow::quoteFetchFinished);
    w.fetchSymbolsAsync({QStringLiteral("ACME")});
    QTRY_COMPARE(spy.count(), 1);
    line = w.summaryQuoteLine();
    QVERIFY(line->isVisible());
    QVERIFY(line->property("stale").toBool());
    QCOMPARE(line->text(), QStringLiteral("Quotes as of %1 — stale").arg(timeText));
    QVERIFY(line->toolTip().contains(QStringLiteral("ACME: offline")));
    QCOMPARE(w.summaryTotal()->text(), total);
    auto *accountPage = w.pages()->widget(2);
    holdings = accountPage->findChild<QLabel *>(QStringLiteral("holdingsSummary"));
    QVERIFY(holdings);
    QVERIFY(holdings->text().contains(QStringLiteral("as of %1, stale").arg(timeText)));
    if (!shots.isEmpty()) {
      QTest::qWait(30);
      QVERIFY(w.grab().save(shots + QStringLiteral("/summary-stale.png")));
    }

    fake.setOffline(false);
    w.fetchSymbolsAsync({QStringLiteral("ACME")});
    QTRY_COMPARE(spy.count(), 2);
    QVERIFY(!w.summaryQuoteLine()->property("stale").toBool());

    const QDateTime old = quoteTime.addDays(-14);
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("ACME"), 1125000, old}, now));
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("BETA"), 950000, old}, now));
    w.refresh();
    line = w.summaryQuoteLine();
    QVERIFY(line->property("stale").toBool());
    QVERIFY(line->toolTip().contains(QStringLiteral("more than one trading session old")));

    for (const QString &symbol : {QStringLiteral("ACME"), QStringLiteral("BETA")}) {
      BrokerageEntry e;
      e.accountId = *broker;
      e.date = QDate(2026, 3, 3);
      e.type = QStringLiteral("sell");
      e.symbol = symbol;
      e.shares = 2 * kSharesScale;
      e.costBasis = 20000;
      QVERIFY(db.addBrokerageEntry(e));
    }
    w.refresh();
    // The brokerage account remains, but it no longer has quoted holdings.
    QVERIFY(w.summaryQuoteLine()->isVisible());
    QCOMPARE(w.summaryQuoteLine()->text(), QStringLiteral("No quotes yet"));
    QVERIFY(!w.summaryQuoteLine()->property("stale").toBool());
  }

  void summaryQuoteLineHiddenWithoutBrokerageAccounts() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2000, 1, 1)});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QVERIFY(!w.summaryQuoteLine()->isVisible());
  }

  void summaryNoQuotesYetScreenshot() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2000, 1, 1)});
    db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 1, QDate(2000, 1, 1)});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.resize(1440, 800);
    QCOMPARE(w.summaryQuoteLine()->text(), QStringLiteral("No quotes yet"));
    QVERIFY(w.summaryQuoteLine()->isVisible());
    QVERIFY(w.menuBar()->isVisible());
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    if (!shots.isEmpty()) {
      QDir().mkpath(shots);
      QTest::qWait(30);
      QVERIFY(w.grab().save(shots + QStringLiteral("/summary-no-quotes-yet.png")));
      QVERIFY(w.grab().save(shots + QStringLiteral("/summary-menu-bar.png")));
    }
  }

  void toolbarCannotBeHiddenAndHasNoContextMenu() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    auto *toolbar = w.findChild<QToolBar *>(QStringLiteral("mainToolBar"));
    QVERIFY(toolbar);
    QVERIFY(toolbar->isVisible());
    QVERIFY(!toolbar->isMovable());
    QVERIFY(!toolbar->isFloatable());
    QCOMPARE(toolbar->contextMenuPolicy(), Qt::PreventContextMenu);
    QCOMPARE(w.contextMenuPolicy(), Qt::PreventContextMenu);
    QVERIFY(!toolbar->toggleViewAction()->isVisible());

    QContextMenuEvent toolbarMenu(QContextMenuEvent::Mouse, toolbar->rect().center(),
                                  toolbar->mapToGlobal(toolbar->rect().center()));
    QApplication::sendEvent(toolbar, &toolbarMenu);
    QTest::qWait(20);
    QVERIFY(!QApplication::activePopupWidget());

    QContextMenuEvent windowMenu(QContextMenuEvent::Mouse, QPoint(4, 4), w.mapToGlobal(QPoint(4, 4)));
    QApplication::sendEvent(&w, &windowMenu);
    QTest::qWait(20);
    QVERIFY(!QApplication::activePopupWidget());
    QVERIFY(toolbar->isVisible());
  }

  void menuBarStaysInTheWindow() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    auto *bar = w.menuBar();
    QVERIFY(bar);
    QCOMPARE(w.menuWidget(), bar);
    QVERIFY(bar->isVisible());
    QVERIFY(!bar->isHidden());
#ifndef Q_OS_MACOS
    QVERIFY(!bar->isNativeMenuBar());
#endif
    QStringList titles;
    for (QAction *action : bar->actions())
      titles << action->text().remove(QLatin1Char('&'));
    QCOMPARE(titles, (QStringList{QStringLiteral("Account"), QStringLiteral("Entry"),
                                  QStringLiteral("View"), QStringLiteral("Help")}));

    auto *view = w.findChild<QMenu *>(QStringLiteral("viewMenu"));
    auto *font = w.findChild<QMenu *>(QStringLiteral("fontSizeMenu"));
    QVERIFY(view && font);
    QVERIFY(view->actions().contains(font->menuAction()));
    QCOMPARE(font->title().remove(QLatin1Char('&')), QStringLiteral("Font Size"));

    QMenu *help = nullptr;
    for (QAction *action : bar->actions()) {
      if (action->text().remove(QLatin1Char('&')) == QLatin1String("Help"))
        help = action->menu();
    }
    QVERIFY(help);
    bool updates = false;
    for (QAction *action : help->actions()) {
      if (action->objectName() == QLatin1String("checkForUpdatesAction") &&
          action->text().remove(QLatin1Char('&')).startsWith(QLatin1String("Check for Updates")))
        updates = true;
    }
    QVERIFY(updates);
  }

  void fontSizeSettingPersists() {
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    for (const auto size : {theme::FontSize::Small, theme::FontSize::Large, theme::FontSize::Medium}) {
      theme::setFontSize(size);
      QCOMPARE(theme::fontSize(), size);
      QSettings settings(qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/zledger/settings.ini"),
                         QSettings::IniFormat);
      const QString expected = size == theme::FontSize::Small ? QStringLiteral("small")
                               : size == theme::FontSize::Large ? QStringLiteral("large")
                                                                : QStringLiteral("medium");
      QCOMPARE(settings.value(QStringLiteral("view/fontSize")).toString(), expected);
    }

    // Simulate a new start: read back what was written, independently of the
    // value currently held in memory.
    QSettings settings(qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/zledger/settings.ini"),
                       QSettings::IniFormat);
    settings.setValue(QStringLiteral("view/fontSize"), QStringLiteral("large"));
    settings.sync();
    theme::loadFontSize();
    QCOMPARE(theme::fontSize(), theme::FontSize::Large);
    {
      Database db;
      QVERIFY(db.open(QStringLiteral(":memory:")));
      FakeQuoteProvider fake;
      QuoteService quotes(db, fake);
      MainWindow w(db, quotes);
      auto *large = w.findChild<QAction *>(QStringLiteral("fontSizeLarge"));
      QVERIFY(large && large->isChecked());
      QVERIFY(w.styleSheet().contains(QStringLiteral("font-size: 14pt;")));
    }
    settings.setValue(QStringLiteral("view/fontSize"), QStringLiteral("unknown"));
    settings.sync();
    theme::loadFontSize();
    QCOMPARE(theme::fontSize(), theme::FontSize::Medium);
  }

  void fontSizeShortcutsStepAndClamp() {
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    theme::setFontSize(theme::FontSize::Medium);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.summaryTable()->setFocus();

    QMenu *view = w.findChild<QMenu *>(QStringLiteral("viewMenu"));
    QMenu *fontMenu = w.findChild<QMenu *>(QStringLiteral("fontSizeMenu"));
    QVERIFY(view && fontMenu);
    QStringList labels;
    for (QAction *a : fontMenu->actions()) {
      QVERIFY(a->isCheckable());
      labels << a->text();
    }
    QCOMPARE(labels, (QStringList{QStringLiteral("&Small"), QStringLiteral("&Medium"), QStringLiteral("&Large")}));
    auto *small = w.findChild<QAction *>(QStringLiteral("fontSizeSmall"));
    auto *medium = w.findChild<QAction *>(QStringLiteral("fontSizeMedium"));
    auto *large = w.findChild<QAction *>(QStringLiteral("fontSizeLarge"));
    QVERIFY(medium->isChecked());

    QTest::keyClick(&w, Qt::Key_Equal, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Large);
    QVERIFY(large->isChecked() && !medium->isChecked() && !small->isChecked());
    QTest::keyClick(&w, Qt::Key_Equal, Qt::ControlModifier);
    QTest::qWait(30);
    QCOMPARE(theme::fontSize(), theme::FontSize::Large);

    QTest::keyClick(&w, Qt::Key_0, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Medium);
    QTest::keyClick(&w, Qt::Key_Plus, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Large);

    QTest::keyClick(&w, Qt::Key_Minus, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Medium);
    QTest::keyClick(&w, Qt::Key_Minus, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Small);
    QTest::keyClick(&w, Qt::Key_Minus, Qt::ControlModifier);
    QTest::qWait(30);
    QCOMPARE(theme::fontSize(), theme::FontSize::Small);
    QVERIFY(small->isChecked() && !medium->isChecked() && !large->isChecked());

    auto *increase = w.findChild<QAction *>(QStringLiteral("fontSizeIncrease"));
    auto *decrease = w.findChild<QAction *>(QStringLiteral("fontSizeDecrease"));
    QVERIFY(increase && decrease);
    QVERIFY(increase->shortcuts().contains(QKeySequence(QKeySequence::ZoomIn)));
    QVERIFY(decrease->shortcuts().contains(QKeySequence(QKeySequence::ZoomOut)));

    QTest::keyClick(&w, Qt::Key_0, Qt::ControlModifier);
    QTRY_COMPARE(theme::fontSize(), theme::FontSize::Medium);
    QVERIFY(medium->isChecked());
    large->trigger();
    QCOMPARE(theme::fontSize(), theme::FontSize::Large);
  }

  void fontSizeScalesTablesRulesAndDialogs() {
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2000, 1, 1)});
    for (int i = 0; i < 3; ++i) {
      BankEntry e;
      e.accountId = *bank;
      e.date = QDate(2026, 3, 2 + i);
      e.description = QStringLiteral("Example entry");
      e.amount = 1000;
      QVERIFY(db.addBankEntry(e));
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    int previousRow = 0;
    qreal previousTotal = 0;
    qreal previousDialog = 0;
    const QStringList names = {QStringLiteral("fontSizeSmall"), QStringLiteral("fontSizeMedium"),
                               QStringLiteral("fontSizeLarge")};
    for (const QString &name : names) {
      w.findChild<QAction *>(name)->trigger();
      w.showSummary();
      QTest::qWait(30);

      const int height = theme::rowHeight();
      QVERIFY(height > previousRow);
      previousRow = height;
      auto *summary = w.summaryTable();
      QCOMPARE(summary->rowHeight(0), height);

      // Measure the actual ruled lines painted below the summary's last row.
      const QImage image = summary->viewport()->grab().toImage();
      const int x = qMin(image.width() - 2, summary->columnViewportPosition(1) + 5);
      const int start = summary->rowViewportPosition(0) + summary->rowHeight(0);
      QVERIFY(start > 0);
      QList<int> rules;
      const int first = summary->rowViewportPosition(0);
      for (int y = qMax(0, first); y < image.height(); ++y) {
        if (image.pixelColor(x, y) == QColor(QStringLiteral("#d5ccb4")))
          rules << y;
      }
      QVERIFY2(rules.size() >= 3, qPrintable(QString::number(rules.size())));
      for (int i = 1; i < rules.size(); ++i)
        QCOMPARE(rules.at(i) - rules.at(i - 1), height);
      QCOMPARE(summary->property("ruledLineSpacing").toInt(), height);

      w.showAccount(*bank);
      QTest::qWait(30);
      auto *entries = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
      QVERIFY(entries);
      for (int row = 0; row < entries->rowCount(); ++row)
        QCOMPARE(entries->rowHeight(row), height);
      QCOMPARE(entries->verticalHeader()->defaultSectionSize(), height);

      const qreal totalSize = QFontInfo(w.summaryTotal()->font()).pointSizeF();
      QVERIFY2(totalSize > previousTotal, qPrintable(QString::number(totalSize)));
      previousTotal = totalSize;
      const qreal quoteSize = QFontInfo(w.summaryQuoteLine()->font()).pointSizeF();
      QCOMPARE(quoteSize, QFontInfo(theme::font()).pointSizeF());

      AccountDialog dialog(&w);
      dialog.show();
      QVERIFY(QTest::qWaitForWindowExposed(&dialog));
      auto *field = dialog.findChild<QLineEdit *>(QStringLiteral("accountName"));
      QVERIFY(field);
      const qreal dialogSize = QFontInfo(field->font()).pointSizeF();
      QCOMPARE(dialogSize, QFontInfo(theme::font()).pointSizeF());
      QVERIFY(dialogSize > previousDialog);
      previousDialog = dialogSize;
      QCOMPARE(QFontInfo(QApplication::font()).pointSizeF(), QFontInfo(theme::font()).pointSizeF());
    }
  }

  void openingBalanceDatesControlRegistersAndSummary() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    {
      AccountDialog dialog;
      auto *picker = dialog.findChild<QDateEdit *>(QStringLiteral("openingDate"));
      QVERIFY(picker);
      QCOMPARE(picker->date(), QDate::currentDate());
      QVERIFY(picker->calendarPopup());
      QVERIFY(picker->isEnabled() && !picker->isReadOnly());
    }

    const QDate opening(2026, 12, 31);
    Account bankAccount{0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, opening};
    Account brokerAccount{0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 200000, 1, opening};
    const auto bank = db.addAccount(bankAccount);
    const auto broker = db.addAccount(brokerAccount);
    QVERIFY(bank && broker);

    auto addBank = [&](QDate date, const QString &description, Cents amount) {
      BankEntry e;
      e.accountId = *bank;
      e.date = date;
      e.description = description;
      e.amount = amount;
      return db.addBankEntry(e).has_value();
    };
    QVERIFY(addBank(QDate(2027, 1, 1), QStringLiteral("New Year deposit"), 5000));
    QVERIFY(addBank(QDate(2027, 1, 2), QStringLiteral("Groceries"), -2500));

    auto addBroker = [&](QDate date, const QString &symbol, Cents cost) {
      BrokerageEntry e;
      e.accountId = *broker;
      e.date = date;
      e.type = QStringLiteral("buy");
      e.symbol = symbol;
      e.shares = kSharesScale;
      e.costBasis = cost;
      return db.addBrokerageEntry(e).has_value();
    };
    QVERIFY(addBroker(QDate(2027, 1, 1), QStringLiteral("ACME"), 10000));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("ACME"), 1200000, now}, now));
    QVERIFY(quotes.storeQuote(Quote{QStringLiteral("OLD"), 500000, now}, now));
    Valuator valuator(db, quotes);

    // December 31, 2026 statement balances; entries start January 1, 2027.
    QCOMPARE(valuator.valueAccount(*db.account(*bank), now).value, Cents(102500));
    QCOMPARE(valuator.valueAccount(*db.account(*broker), now).value, Cents(202000));
    QCOMPARE(valuator.summary(now).total, Cents(304500));

    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.sidebar()->setCurrentRow(1);
    auto bankTable = [&] {
      return w.pages()->widget(1)->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    };
    auto *t = bankTable();
    QVERIFY(t);
    QCOMPARE(t->rowCount(), 3);
    QCOMPARE(t->property("openingRow").toInt(), 0);
    QCOMPARE(t->item(0, 1)->text(), QStringLiteral("Opening balance, 2026-12-31"));
    QCOMPARE(t->item(0, 4)->text(), formatCents(100000));
    QCOMPARE(t->item(0, 8)->text(), formatCents(100000));
    QCOMPARE(t->item(1, 8)->text(), formatCents(105000));
    QCOMPARE(t->item(2, 8)->text(), formatCents(102500));

    // Saving through the dialog before the opening date warns but saves.
    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<BankEntryDialog *>(QApplication::activeModalWidget());
      if (!dialog) {
        failure = QStringLiteral("bank dialog did not open");
        return;
      }
      auto *warning = dialog->findChild<QLabel *>(QStringLiteral("openingDateWarning"));
      if (!warning || warning->isVisible())
        failure = QStringLiteral("unexpected initial warning");
      dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"))->setDate(QDate(2026, 12, 30));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"))->setText(QStringLiteral("Earlier purchase"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->setText(QStringLiteral("-75.00"));
      QTest::keyClick(dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount")), Qt::Key_Return);
      if (!warning || !warning->isVisible() || !warning->text().contains(QStringLiteral("2026-12-31")))
        failure = QStringLiteral("saving before the opening date did not show a warning");

      dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"))->setDate(opening);
      dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"))->setText(QStringLiteral("Entry on opening date"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->setText(QStringLiteral("1.00"));
      QTest::keyClick(dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount")), Qt::Key_Return);
      if (warning && warning->isVisible())
        failure = QStringLiteral("an entry on the opening date should not warn");
      dialog->reject();
    });
    w.newEntry();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.bankEntries(*bank).size(), 4);

    t = bankTable();
    QCOMPARE(t->rowCount(), 5);
    QCOMPARE(t->property("openingRow").toInt(), 1);
    QCOMPARE(t->item(0, 3)->text(), QStringLiteral("Earlier purchase"));
    QVERIFY(t->item(0, 3)->data(theme::kPreOpeningMarkerRole).toBool());
    QVERIFY(t->item(0, 3)->toolTip().contains(QStringLiteral("before opening date, not in balance")));
    QCOMPARE(t->item(0, 8)->text(), QStringLiteral("—"));
    QVERIFY(t->item(0, 0)->toolTip().contains(QStringLiteral("before opening date, not in balance")));
    QCOMPARE(t->item(1, 8)->text(), formatCents(100000));
    QCOMPARE(t->item(2, 8)->text(), formatCents(100100));
    QCOMPARE(t->item(4, 8)->text(), formatCents(102600));

    // The opening row is fixed and cannot be edited as an entry.
    t->setCurrentCell(1, 0);
    w.editEntry();
    QCOMPARE(db.bankEntries(*bank).size(), 4);

    w.sidebar()->setCurrentRow(2);
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<BrokerageEntryDialog *>(QApplication::activeModalWidget());
      if (!dialog) {
        failure = QStringLiteral("brokerage dialog did not open");
        return;
      }
      dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"))->setDate(QDate(2026, 12, 29));
      dialog->findChild<QLineEdit *>(QStringLiteral("entrySymbol"))->setText(QStringLiteral("old"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryShares"))->setText(QStringLiteral("1"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryCost"))->setText(QStringLiteral("40.00"));
      QTest::keyClick(dialog->findChild<QLineEdit *>(QStringLiteral("entryCost")), Qt::Key_Return);
      auto *warning = dialog->findChild<QLabel *>(QStringLiteral("openingDateWarning"));
      if (!warning || !warning->isVisible())
        failure = QStringLiteral("brokerage entry before the opening date did not warn");
      dialog->reject();
    });
    fake.setQuote(QStringLiteral("OLD"), 500000, now);
    w.newEntry();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.brokerageEntries(*broker).size(), 2);

    const AccountValue bv = valuator.valueAccount(*db.account(*broker), now);
    QCOMPARE(bv.cash, Cents(190000));
    QCOMPARE(bv.holdings.size(), 1);
    QCOMPARE(bv.holdings.first().position.symbol, QStringLiteral("ACME"));
    QCOMPARE(bv.value, Cents(202000));
    QCOMPARE(quotes.heldSymbols(), QStringList{QStringLiteral("ACME")});
    auto *bt = w.pages()->widget(2)->findChild<QTableWidget *>(QStringLiteral("brokerageEntries"));
    QVERIFY(bt);
    QCOMPARE(bt->rowCount(), 3);
    QVERIFY(bt->item(0, 2)->data(theme::kPreOpeningMarkerRole).toBool());
    QVERIFY(bt->item(0, 2)->toolTip().contains(QStringLiteral("before opening date, not in balance")));
    QCOMPARE(bt->item(0, 10)->text(), QStringLiteral("—"));
    QCOMPARE(bt->item(1, 1)->text(), QStringLiteral("Opening balance, 2026-12-31"));
    QCOMPARE(bt->item(1, 10)->text(), formatCents(200000));
    QCOMPARE(bt->item(2, 10)->text(), formatCents(190000));
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(304600)));

    // Editing an account with entries still allows changing the opening date.
    w.sidebar()->setCurrentRow(1);
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<AccountDialog *>(QApplication::activeModalWidget());
      if (!dialog) {
        failure = QStringLiteral("account dialog did not open");
        return;
      }
      auto *picker = dialog->findChild<QDateEdit *>(QStringLiteral("openingDate"));
      if (!picker || !picker->isEnabled() || picker->isReadOnly() || picker->date() != opening) {
        failure = QStringLiteral("opening date is not editable");
        dialog->reject();
        return;
      }
      picker->setDate(QDate(2027, 1, 2));
      bool saved = false;
      for (auto *button : dialog->findChildren<QPushButton *>()) {
        if (button->text() == QLatin1String("Save")) {
          button->click();
          saved = true;
          break;
        }
      }
      if (!saved || dialog->isVisible()) {
        failure = QStringLiteral("account dialog did not save");
        dialog->reject();
      }
    });
    w.editAccount();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.account(*bank)->openingDate, QDate(2027, 1, 2));
    QCOMPARE(valuator.valueAccount(*db.account(*bank), now).value, Cents(97500));
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = %1").arg(formatCents(299500)));

    // Restore the statement date for the screenshot.
    Account restored = *db.account(*bank);
    restored.openingDate = opening;
    QVERIFY(db.updateAccount(restored));
    w.refresh();
    w.sidebar()->setCurrentRow(1);
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    QCOMPARE(w.size(), QSize(1440, 800));
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    const QList<QPair<theme::FontSize, QString>> sizes = {
        {theme::FontSize::Small, QStringLiteral("small")},
        {theme::FontSize::Medium, QStringLiteral("medium")},
        {theme::FontSize::Large, QStringLiteral("large")}};
    for (const auto &size : sizes) {
      const QString action = QStringLiteral("fontSize") + size.second.left(1).toUpper() + size.second.mid(1);
      w.findChild<QAction *>(action)->trigger();
      // Large text is checked on a full-HD-sized window; the others use the default size.
      if (size.first == theme::FontSize::Large)
        w.resize(1920, 1000);
      else
        w.resize(1440, 800);
      for (int page = 1; page <= 2; ++page) {
        w.sidebar()->setCurrentRow(page);
        w.statusBar()->clearMessage();
        QTest::qWait(30);
        const bool bankPage = page == 1;
        auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(
            bankPage ? QStringLiteral("bankEntries") : QStringLiteral("brokerageEntries"));
        QVERIFY(table);
        int totalWidth = 0;
        for (int c = 0; c < table->columnCount(); ++c) {
          totalWidth += table->columnWidth(c);
          QFont headerFont = theme::font();
          headerFont.setBold(true);
          const QString title = table->horizontalHeaderItem(c)->text();
          QVERIFY2(table->columnWidth(c) >= QFontMetrics(headerFont).horizontalAdvance(title) + 2 * theme::scaled(5),
                   qPrintable(title));
          for (int row = 0; row < table->rowCount(); ++row) {
            const auto *item = table->item(row, c);
            if (!item)
              continue;
            const QFontMetrics metrics(item->data(theme::kOpeningRole).toBool() ? headerFont : theme::font());
            int needed = 0;
            if (item->data(theme::kPreOpeningMarkerRole).toBool()) {
              needed = qMax(8, metrics.ascent() - theme::scaled(2)) + theme::scaled(5) +
                       metrics.horizontalAdvance(theme::preOpeningMarker());
            } else if (item->data(theme::kOpeningRole).toBool() && c == 1) {
              int spanned = 0;
              for (int k = 0; k < table->columnSpan(row, c); ++k)
                spanned += table->columnWidth(c + k);
              QVERIFY(spanned >= metrics.horizontalAdvance(item->text()) + 2 * theme::scaled(5));
              continue;
            } else if (c != (bankPage ? 3 : 2) && title != QLatin1String("Notes")) {
              needed = metrics.horizontalAdvance(item->text());
            }
            const QString message = QStringLiteral("%1, %2, row %3, column %4: '%5' needs %6, has %7")
                                        .arg(size.second, table->objectName())
                                        .arg(row).arg(c).arg(item->text()).arg(needed)
                                        .arg(table->columnWidth(c));
            QVERIFY2(table->columnWidth(c) >= needed + (needed > 0 ? 2 * theme::scaled(5) : 0),
                     qPrintable(message));
          }
        }
        const QString message = QStringLiteral("%1 %2: columns need %3, viewport is %4")
                                    .arg(size.second, table->objectName())
                                    .arg(totalWidth).arg(table->viewport()->width());
        QVERIFY2(totalWidth <= table->viewport()->width(), qPrintable(message));
        QCOMPARE(table->horizontalScrollBar()->maximum(), 0);
        if (!shots.isEmpty()) {
          QDir().mkpath(shots);
          QString file = bankPage ? QStringLiteral("/account-opening-balance")
                                  : QStringLiteral("/brokerage-opening-balance");
          if (size.first != theme::FontSize::Medium)
            file += QLatin1Char('-') + size.second;
          QVERIFY(w.grab().save(shots + file + QStringLiteral(".png")));
        }
      }
    }
  }

  void setupDialogWarnsPasswordIsUnrecoverable() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    AuthManager auth(db);
    SetupDialog setup(auth);
    auto *intro = setup.findChild<QLabel *>(QStringLiteral("setupIntro"));
    QVERIFY(intro);
    QVERIFY(intro->text().contains(QStringLiteral("no way to recover"), Qt::CaseInsensitive));
  }

  void brokerageDialogClarifiesCostBasisAndFees() {
    BrokerageEntryDialog dialog(1, true, [](BrokerageEntry &, QString *) { return true; });
    auto *type = dialog.findChild<QComboBox *>(QStringLiteral("entryType"));
    auto *costLabel = dialog.findChild<QLabel *>(QStringLiteral("entryCostLabel"));
    auto *cost = dialog.findChild<QLineEdit *>(QStringLiteral("entryCost"));
    auto *fees = dialog.findChild<QLineEdit *>(QStringLiteral("entryFees"));
    auto *cash = dialog.findChild<QLineEdit *>(QStringLiteral("entryCash"));
    QVERIFY(type && costLabel && cost && fees && cash);

    type->setCurrentText(QStringLiteral("buy"));
    QCOMPARE(costLabel->text(), QStringLiteral("Cost basis (pre-fee):"));
    QVERIFY(cost->toolTip().contains(QStringLiteral("before fees")));

    type->setCurrentText(QStringLiteral("sell"));
    QCOMPARE(costLabel->text(), QStringLiteral("Proceeds (pre-fee):"));
    QVERIFY(cost->toolTip().contains(QStringLiteral("deducted from cash")));

    type->setCurrentText(QStringLiteral("div"));
    QCOMPARE(costLabel->text(), QStringLiteral("Amount:"));

    type->setCurrentText(QStringLiteral("reinvest"));
    QCOMPARE(costLabel->text(), QStringLiteral("Cost basis (pre-fee):"));
    QVERIFY(cost->toolTip().contains(QStringLiteral("No cash effect")));

    type->setCurrentText(QStringLiteral("fee"));
    QCOMPARE(costLabel->text(), QStringLiteral("Amount (pre-fee):"));

    QVERIFY(!fees->toolTip().isEmpty());
    QCOMPARE(cash->placeholderText(), QStringLiteral("Optional override"));
  }


  void backupMenuItemsAndSettingsSection() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    db.attachEncryptedPath(path);
    AuthManager auth(db);
    const QString password = QStringLiteral("synthetic ui password");
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    BackupScheduler scheduler(db);
    scheduler.setHomeForTests(dir.filePath("home"));
#ifdef Q_OS_MACOS
    QVERIFY(QDir().mkpath(dir.filePath("home/Library/CloudStorage/Box-Box")));
#endif
    w.setBackupScheduler(&scheduler);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    QMenu *account = nullptr;
    for (QAction *top : w.menuBar()->actions())
      if (top->text() == QStringLiteral("&Account"))
        account = top->menu();
    QVERIFY(account);
    QCOMPARE(w.menuBar()->actions().first()->text(), QStringLiteral("&Account"));
    auto *backupNow = w.findChild<QAction *>(QStringLiteral("backUpNowAction"));
    auto *restore = w.findChild<QAction *>(QStringLiteral("restoreBackupAction"));
    QVERIFY(backupNow && restore);
    QVERIFY(account->actions().contains(backupNow));
    QVERIFY(account->actions().contains(restore));
    QCOMPARE(backupNow->text(), QStringLiteral("&Back Up Now"));
    QCOMPARE(restore->text(), QStringLiteral("&Restore from Backup…"));

    // Close the confirmation automatically so the test does not block.
    QTimer closeConfirmation;
    connect(&closeConfirmation, &QTimer::timeout, &w, [&] {
      if (auto *dialog = w.findChild<QDialog *>(QStringLiteral("backupSavedDialog")))
        dialog->accept();
    });
    closeConfirmation.start(10);
    backupNow->trigger();
    closeConfirmation.stop();
    QCOMPARE(scheduler.backupsWritten(), 1);
    const QString folder = scheduler.folder();
    QVERIFY(folder.startsWith(dir.path() + QLatin1Char('/')));
    QCOMPARE(QDir(folder).entryList(QDir::Files).size(), 1);

    const theme::FontSize original = theme::fontSize();
    for (const auto size : {theme::FontSize::Medium, theme::FontSize::Large}) {
      theme::setFontSize(size);
      w.showSettings();
      auto *dialog = w.findChild<QDialog *>(QStringLiteral("settingsDialog"));
      QVERIFY(dialog);
      auto *section = dialog->findChild<QGroupBox *>(QStringLiteral("backupSettings"));
      QVERIFY(section);
      auto *folderEdit = section->findChild<QLineEdit *>(QStringLiteral("backupFolder"));
      QVERIFY(folderEdit);
      Q_UNUSED(folder);
      QCOMPARE(folderEdit->text(), Backup::defaultFolder(QDir::homePath(), Backup::currentPlatform()));
      QCOMPARE(folderEdit->toolTip(), folderEdit->text());
      QVERIFY(section->findChild<QPushButton *>(QStringLiteral("backupFolderChoose")));
      QVERIFY(section->findChild<QPushButton *>(QStringLiteral("settingsBackUpNow")));
      auto *last = section->findChild<QLabel *>(QStringLiteral("backupLastTime"));
      QVERIFY(last);
      QVERIFY(last->text() != QStringLiteral("Never"));
      auto *warning = section->findChild<QLabel *>(QStringLiteral("backupPasswordWarning"));
      QVERIFY(warning);
      QCOMPARE(warning->text(), Backup::passwordWarning());
      QVERIFY(warning->text().contains(QStringLiteral("cannot be opened or recovered")));
      QVERIFY(warning->text().contains(QStringLiteral("nobody can reset it")));
      QTest::qWait(50);
      QVERIFY(warning->width() <= section->width());
      const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
      if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        QVERIFY(dialog->grab().save(shots + QStringLiteral("/backup-settings-%1.png")
                                              .arg(size == theme::FontSize::Large ? "large" : "medium")));
      }
      dialog->close();
      QTest::qWait(20);
    }
    theme::setFontSize(original);
  }

  void backupFeedbackSuccess() {
    QTemporaryDir dir;
    Database db;
    db.attachEncryptedPath(dir.filePath("ledger.sqlite"));
    AuthManager auth(db);
    const QString password = QStringLiteral("synthetic ui password");
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
    db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});
    const theme::FontSize original = theme::fontSize();
    theme::setFontSize(theme::FontSize::Medium);

    QString folder = dir.filePath("backups");
    const QString screenFolder = qEnvironmentVariable("ZLEDGER_BACKUP_SCREENSHOT_FOLDER");
    if (!screenFolder.isEmpty())
      folder = screenFolder;
    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), folder));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    BackupScheduler scheduler(db);
    const QDateTime now = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch());
    scheduler.setClockForTests([now] { return now; });
    MainWindow w(db, quotes);
    w.setBackupScheduler(&scheduler);
    QList<QUrl> opened;
    w.setBackupFolderOpener([&](const QUrl &url) {
      opened.append(url);
      return true;
    });
    w.resize(1200, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    auto *status = w.findChild<QLabel *>(QStringLiteral("lastBackupStatus"));
    QVERIFY(status);
    QCOMPARE(status->text(), QStringLiteral("Last backup: never"));

    int seen = 0;
    QString title, file, shownFolder, tip, time, initialStatus;
    bool modal = false, hasOpen = false, okDefault = false;
    QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    QTimer closer;
    connect(&closer, &QTimer::timeout, &w, [&] {
      auto *dialog = w.findChild<QDialog *>(QStringLiteral("backupSavedDialog"));
      if (!dialog || !dialog->isVisible())
        return;
      closer.stop();
      ++seen;
      title = dialog->windowTitle();
      modal = dialog->isModal();
      file = dialog->findChild<QLabel *>(QStringLiteral("backupSavedFile"))->text();
      auto *folderLabel = dialog->findChild<QLabel *>(QStringLiteral("backupSavedFolder"));
      shownFolder = folderLabel->text();
      tip = folderLabel->toolTip();
      time = dialog->findChild<QLabel *>(QStringLiteral("backupSavedTime"))->text();
      initialStatus = w.statusBar()->currentMessage();
      auto *open = dialog->findChild<QPushButton *>(QStringLiteral("backupOpenFolder"));
      auto *ok = dialog->findChild<QPushButton *>(QStringLiteral("backupSavedOk"));
      hasOpen = open != nullptr;
      okDefault = ok && ok->isDefault();
      if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        dialog->grab().save(shots + QStringLiteral("/backup-success.png"));
      }
      if (open)
        open->click();
      if (ok)
        ok->click();
      else
        dialog->reject();
    });
    closer.start(10);
    auto *action = w.findChild<QAction *>(QStringLiteral("backUpNowAction"));
    QVERIFY(action);
    action->trigger();
    closer.stop();

    QCOMPARE(seen, 1);
    QCOMPARE(title, QStringLiteral("Backup Saved"));
    QVERIFY(modal);
    QVERIFY(hasOpen);
    QVERIFY(okDefault);
    const QStringList files = QDir(folder).entryList(QDir::Files);
    QCOMPARE(files.size(), 1);
    QCOMPARE(file, files.first());
    const QString expectedFolder = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(folder).absoluteFilePath()));
    if (shownFolder != expectedFolder) {
      QVERIFY(shownFolder.contains(QChar(0x2026)) || shownFolder.contains(QStringLiteral("...")));
      QVERIFY(shownFolder.endsWith(QStringLiteral("/backups")));
    }
    QCOMPARE(tip, expectedFolder);
    QCOMPARE(time, now.toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP")));
    QCOMPARE(opened.size(), 1);
    QCOMPARE(opened.first(), QUrl::fromLocalFile(QDir::cleanPath(QFileInfo(folder).absoluteFilePath())));
    QVERIFY(QFileInfo(opened.first().toLocalFile()).isDir());
    const QString message = QStringLiteral("Backup saved %1").arg(now.toLocalTime().toString(QStringLiteral("h:mm AP")));
    QCOMPARE(initialStatus, message);
    QCOMPARE(w.statusBar()->currentMessage(), message);
    QCOMPARE(status->text(), QStringLiteral("Last backup: just now"));

    w.setIdleCountdown(5 * 60 * 1000);
    auto *idle = w.findChild<QLabel *>(QStringLiteral("idleLockCountdown"));
    QVERIFY(idle && idle->isVisible());
    for (const auto size : {theme::FontSize::Small, theme::FontSize::Medium, theme::FontSize::Large}) {
      theme::setFontSize(size);
      w.refresh();
      QTest::qWait(20);
      QVERIFY(status->isVisible());
      QVERIFY(idle->isVisible());
      QVERIFY(status->height() >= status->fontMetrics().height());
      QVERIFY(w.statusBar()->rect().contains(status->geometry()));
      QVERIFY(w.statusBar()->rect().contains(idle->geometry()));
      QVERIFY(!status->geometry().intersects(idle->geometry()));
    }
    theme::setFontSize(theme::FontSize::Medium);
    w.refresh();
    QTest::qWait(20);
    if (!shots.isEmpty()) {
      w.statusBar()->clearMessage();
      QApplication::processEvents();
      const QImage full = w.grab().toImage();
      QVERIFY(w.statusBar()->grab().save(shots + QStringLiteral("/backup-status-bar.png")));
      QVERIFY(full.save(shots + QStringLiteral("/backup-status-window.png")));
    }

    // A long folder is elided in the middle; the tooltip keeps the whole path.
    QString longFolder = dir.filePath("long");
    for (int i = 0; i < 8; ++i)
      longFolder += QStringLiteral("/segment-of-a-long-folder-%1").arg(i);
    QVERIFY(QDir().mkpath(longFolder));
    int longOpens = 0;
    QString longFull;
    bool openerWorks = true;
    QDialog *longDialog = makeBackupSavedDialog(&w, longFolder + QStringLiteral("/sample.zledger-backup"), now,
                                                [&](const QUrl &url) {
                                                  ++longOpens;
                                                  openerWorks = url == QUrl::fromLocalFile(longFolder);
                                                  return false;
                                                });
    longDialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(longDialog));
    QTest::qWait(20);
    auto *longLabel = longDialog->findChild<QLabel *>(QStringLiteral("backupSavedFolder"));
    QVERIFY(longLabel);
    longFull = QDir::toNativeSeparators(QDir::cleanPath(longFolder));
    const QString elided = longLabel->text();
    const QString longTip = longLabel->toolTip();
    longDialog->findChild<QPushButton *>(QStringLiteral("backupOpenFolder"))->click();
    const bool openErrorShown = longDialog->findChild<QLabel *>(QStringLiteral("backupOpenFolderError"))->isVisible();
    delete longDialog;
    QVERIFY(elided != longFull);
    QVERIFY(elided.contains(QChar(0x2026)) || elided.contains(QStringLiteral("...")));
    QCOMPARE(longTip, longFull);
    QCOMPARE(longOpens, 1);
    QVERIFY(openerWorks);
    QVERIFY(openErrorShown);
    theme::setFontSize(original);
  }

  void backupFeedbackFailures_data() {
    QTest::addColumn<QString>("kind");
    QTest::newRow("read-only") << QStringLiteral("readonly");
    QTest::newRow("missing") << QStringLiteral("missing");
    QTest::newRow("not-a-folder") << QStringLiteral("file");
    QTest::newRow("live-ledger") << QStringLiteral("live");
    QTest::newRow("write-error") << QStringLiteral("transaction");
  }

  void backupFeedbackFailures() {
    QFETCH(QString, kind);
    QTemporaryDir dir;
    const QString liveDir = dir.filePath("live");
    QVERIFY(QDir().mkpath(liveDir));
    Database db;
    db.attachEncryptedPath(liveDir + QStringLiteral("/ledger.sqlite"));
    AuthManager auth(db);
    const QString password = QStringLiteral("synthetic ui password");
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);

    const QString screenFolder = qEnvironmentVariable("ZLEDGER_BACKUP_SCREENSHOT_FOLDER");
    const QString readOnly = !screenFolder.isEmpty() && kind == QLatin1String("readonly")
                                 ? screenFolder + QStringLiteral("-readonly")
                                 : dir.filePath("read-only-backups");
    QVERIFY(QDir().mkpath(readOnly));
    struct RestorePermissions {
      QString path;
      ~RestorePermissions() {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
      }
    } restore{readOnly};

    QString folder = readOnly;
    QString expected;
    if (kind == QLatin1String("readonly") || kind == QLatin1String("missing")) {
#ifdef Q_OS_UNIX
      if (geteuid() == 0)
        QSKIP("Root can write to read-only folders.");
#endif
      QVERIFY(QFile::setPermissions(readOnly, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
      expected = QStringLiteral("not writable");
      if (kind == QLatin1String("missing")) {
        folder = readOnly + QStringLiteral("/missing");
        expected = QStringLiteral("folder is missing");
      }
    } else if (kind == QLatin1String("file")) {
      folder = dir.filePath("not-a-folder");
      QFile f(folder);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.close();
      expected = QStringLiteral("not a folder");
    } else if (kind == QLatin1String("live")) {
      folder = liveDir;
      expected = QStringLiteral("cannot be the folder that holds the live ledger");
    } else {
      expected = QStringLiteral("Cannot back up while a database transaction is open.");
    }
    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), folder));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    BackupScheduler scheduler(db);
    MainWindow w(db, quotes);
    w.setBackupScheduler(&scheduler);
    int opens = 0;
    w.setBackupFolderOpener([&](const QUrl &) {
      ++opens;
      return true;
    });
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    if (kind == QLatin1String("transaction"))
      QVERIFY(db.db().transaction());

    int seen = 0;
    QString title, text;
    bool modal = false;
    const theme::FontSize original = theme::fontSize();
    theme::setFontSize(theme::FontSize::Medium);
    QTimer closer;
    connect(&closer, &QTimer::timeout, &w, [&] {
      auto *box = w.findChild<QDialog *>(QStringLiteral("backupFailedDialog"));
      if (!box || !box->isVisible())
        return;
      closer.stop();
      ++seen;
      title = box->windowTitle();
      for (QLabel *label : box->findChildren<QLabel *>())
        text += label->text() + QLatin1Char('\n');
      modal = box->isModal();
      const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
      if (!shots.isEmpty() && kind == QLatin1String("readonly")) {
        QDir().mkpath(shots);
        box->grab().save(shots + QStringLiteral("/backup-error.png"));
      }
      box->accept();
    });
    closer.start(10);
    w.findChild<QAction *>(QStringLiteral("backUpNowAction"))->trigger();
    closer.stop();
    if (kind == QLatin1String("transaction"))
      db.db().rollback();
    theme::setFontSize(original);

    QCOMPARE(seen, 1);
    QCOMPARE(title, QStringLiteral("Backup Failed"));
    QVERIFY(modal);
    QVERIFY2(text.contains(expected), qPrintable(text));
    QVERIFY(!text.contains(password));
    QCOMPARE(opens, 0);
    QCOMPARE(scheduler.backupsWritten(), 0);
    QCOMPARE(w.findChild<QLabel *>(QStringLiteral("lastBackupStatus"))->text(), QStringLiteral("Last backup: never"));

    // Encryption failures are reported with the same plain error dialog.
    QDialog *encryption = makeBackupFailedDialog(&w, QStringLiteral("Could not encrypt the backup. No backup was saved."));
    auto *reason = encryption->findChild<QLabel *>(QStringLiteral("backupFailedReason"));
    QVERIFY(reason);
    QVERIFY(reason->text().contains(QStringLiteral("Could not encrypt the backup.")));
    delete encryption;
  }

  void backupStatusFollowsAutomaticBackups() {
    QTemporaryDir dir;
    Database db;
    db.attachEncryptedPath(dir.filePath("ledger.sqlite"));
    AuthManager auth(db);
    const QString password = QStringLiteral("synthetic ui password");
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
    const QString folder = dir.filePath("backups");
    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), folder));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    BackupScheduler scheduler(db);
    QDateTime clock = QDateTime::currentDateTimeUtc();
    scheduler.setClockForTests([&] { return clock; });
    MainWindow w(db, quotes);
    w.setBackupScheduler(&scheduler);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto *status = w.findChild<QLabel *>(QStringLiteral("lastBackupStatus"));
    auto *warning = w.findChild<QLabel *>(QStringLiteral("backupFailureStatus"));
    QVERIFY(status && warning);
    QCOMPARE(status->text(), QStringLiteral("Last backup: never"));
    QVERIFY(!warning->isVisible());

    int dialogs = 0;
    QTimer watcher;
    connect(&watcher, &QTimer::timeout, &w, [&] {
      for (QWidget *top : QApplication::topLevelWidgets()) {
        if (auto *dialog = qobject_cast<QDialog *>(top); dialog && dialog->isVisible()) {
          ++dialogs;
          dialog->reject();
        }
      }
    });
    watcher.start(10);

    // Daily backup.
    QVERIFY(scheduler.runDailyIfDue());
    QCOMPARE(status->text(), QStringLiteral("Last backup: just now"));
    QVERIFY(w.statusBar()->currentMessage().startsWith(QStringLiteral("Automatic backup saved ")));
    QVERIFY(status->toolTip().contains(
        Backup::lastBackupUtc(db).toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP"))));

    // Relative time is refreshed by the periodic timer.
    QVERIFY(db.setSetting(QLatin1String(Backup::kLastBackupSetting),
                          QDateTime::currentDateTimeUtc().addSecs(-3 * 60 * 60).toString(Qt::ISODate)));
    auto *timer = w.findChild<QTimer *>(QStringLiteral("statusRefreshTimer"));
    QVERIFY(timer);
    QCOMPARE(timer->interval(), 60 * 1000);
    QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
    QCOMPARE(status->text(), QStringLiteral("Last backup: 3 hours ago"));

    // Backup before close or lock.
    QVERIFY(db.setSetting(QStringLiteral("idle_lock_minutes"), QStringLiteral("30")));
    QVERIFY(scheduler.backupBeforeClose());
    QCOMPARE(status->text(), QStringLiteral("Last backup: just now"));
    QCOMPARE(scheduler.backupsWritten(), 2);

    // Automatic failure: a quiet warning that remains until a backup succeeds.
    const QString blocked = dir.filePath("blocked");
    QFile f(blocked);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();
    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), blocked));
    clock = QDateTime::currentDateTimeUtc().addDays(2);
    QVERIFY(!scheduler.runDailyIfDue());
    QVERIFY(warning->isVisible());
    QCOMPARE(warning->text(), QStringLiteral("Last backup failed — see Account > Settings > Backup"));
    QVERIFY(warning->toolTip().contains(QStringLiteral("not a folder")));
    QCOMPARE(status->text(), QStringLiteral("Last backup: just now"));

    // The warning survives a new window, as after locking.
    {
      MainWindow next(db, quotes);
      next.setBackupScheduler(&scheduler);
      next.show();
      QVERIFY(next.findChild<QLabel *>(QStringLiteral("backupFailureStatus"))->isVisible());
      QCOMPARE(next.findChild<QLabel *>(QStringLiteral("lastBackupStatus"))->text(), QStringLiteral("Last backup: just now"));
    }

    // Repeated failure does not open dialogs.
    QVERIFY(!scheduler.backupBeforeClose());
    QVERIFY(warning->isVisible());

    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), folder));
    QVERIFY(db.setSetting(QStringLiteral("idle_lock_minutes"), QStringLiteral("20")));
    clock = QDateTime::currentDateTimeUtc();
    QVERIFY(scheduler.backupBeforeClose());
    QVERIFY(!warning->isVisible());
    QCOMPARE(status->text(), QStringLiteral("Last backup: just now"));
    QTest::qWait(30);
    QCOMPARE(dialogs, 0);
  }

  void restoreConfirmationShowsSummaryAndWarning() {
    Backup::Summary s;
    s.header.createdUtc = QDateTime(QDate(2027, 1, 5), QTime(14, 30), QTimeZone::utc());
    s.header.appVersion = QStringLiteral("0.4.0");
    s.header.schemaVersion = Database::kSchemaVersion;
    s.accounts = 3;
    s.entries = 42;
    s.grandTotal = 123456789;
    const theme::FontSize original = theme::fontSize();
    for (const auto size : {theme::FontSize::Medium, theme::FontSize::Large}) {
      theme::setFontSize(size);
      QDialog *dialog = makeRestoreConfirmDialog(nullptr, s);
      dialog->show();
      QVERIFY(QTest::qWaitForWindowExposed(dialog));
      QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("restoreAccounts"))->text(), QStringLiteral("3"));
      QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("restoreEntries"))->text(), QStringLiteral("42"));
      QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("restoreTotal"))->text(), QStringLiteral("$1,234,567.89"));
      QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("restoreAppVersion"))->text(), QStringLiteral("zledger 0.4.0"));
      auto *warning = dialog->findChild<QLabel *>(QStringLiteral("backupPasswordWarning"));
      QVERIFY(warning);
      QCOMPARE(warning->text(), Backup::passwordWarning());
      auto *button = dialog->findChild<QPushButton *>(QStringLiteral("restoreConfirmButton"));
      QVERIFY(button);
      QVERIFY(!button->isDefault());
      QTest::qWait(50);
      for (const char *name : {"restoreReplaceNote", "backupPasswordWarning"}) {
        auto *label = dialog->findChild<QLabel *>(QLatin1String(name));
        QVERIFY(label->wordWrap());
        QVERIFY2(label->height() >= label->heightForWidth(label->width()), name);
      }
      const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
      if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        const QString tag = size == theme::FontSize::Large ? QStringLiteral("large") : QStringLiteral("medium");
        QVERIFY(dialog->grab().save(shots + QStringLiteral("/restore-confirmation-%1.png").arg(tag)));
        QVERIFY(warning->grab().save(shots + QStringLiteral("/backup-warning-%1.png").arg(tag)));
      }
      delete dialog;
    }
    theme::setFontSize(original);
  }

  void restoreReloadsWindowWithRestoredLedger() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    Database db;
    db.attachEncryptedPath(path);
    AuthManager auth(db);
    const QString password = QStringLiteral("synthetic ui password");
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
    const auto checking = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});
    QVERIFY(checking.has_value());
    QString written;
    QVERIFY(Backup::writeBackup(db, dir.filePath("backups"), QDateTime::currentDateTime(), QStringLiteral("0.4.0"), &written));
    db.addAccount({0, QStringLiteral("Sample Savings"), AccountType::Bank, 100000, 1, QDate(2026, 12, 31)});

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QCOMPARE(w.summaryTable()->rowCount(), 2);
    w.showAccount(*checking);

    auto opened = Backup::openBackup(written, password);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    const auto r = Backup::restore(db, opened, password, QDateTime::currentDateTime());
    QVERIFY2(r.ok, qPrintable(r.error));
    opened.wipe();
    w.refresh();
    w.showSummary();
    QCOMPARE(w.summaryTable()->rowCount(), 1);
    QCOMPARE(w.summaryTable()->item(0, 0)->text(), QStringLiteral("Sample Checking"));
    QCOMPARE(w.pages()->currentIndex(), 0);
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Total = $2,500.00"));
  }
  void reconcileMenuActionsFollowSelectedAccount() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto bank = db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    const auto brok = db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 1, QDate(2026, 12, 31)});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto *reconcile = w.findChild<QAction *>(QStringLiteral("reconcileAction"));
    auto *history = w.findChild<QAction *>(QStringLiteral("reconcileHistoryAction"));
    QVERIFY(reconcile && history);
    QMenu *accountMenu = nullptr;
    for (auto *menu : w.menuBar()->findChildren<QMenu *>())
      if (menu->title().remove(QLatin1Char('&')) == QLatin1String("Account"))
        accountMenu = menu;
    QVERIFY(accountMenu);
    QVERIFY(accountMenu->actions().contains(reconcile));
    QVERIFY(accountMenu->actions().contains(history));
    QCOMPARE(reconcile->text().remove(QLatin1Char('&')), QStringLiteral("Reconcile…"));

    w.showSummary();
    QVERIFY(!reconcile->isEnabled());
    QVERIFY(!history->isEnabled());
    w.showAccount(*bank);
    QVERIFY(reconcile->isEnabled());
    QVERIFY(history->isEnabled());
    w.showAccount(*brok);
    QVERIFY(!reconcile->isEnabled());
    QVERIFY(!history->isEnabled());
    w.showSummary();
    w.summaryTable()->setCurrentCell(0, 0);
    w.summaryTable()->selectRow(0);
    QCoreApplication::processEvents();
  }

  void reconcileDialogGatesFinishAndKeepsTicks() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    auto add = [&](QDate d, const QString &desc, Cents amount) {
      BankEntry e;
      e.accountId = id;
      e.date = d;
      e.description = desc;
      e.amount = amount;
      return *db.addBankEntry(e);
    };
    add(QDate(2027, 1, 4), QStringLiteral("Example deposit"), 25000);
    add(QDate(2027, 1, 6), QStringLiteral("Example rent"), -80000);
    add(QDate(2027, 1, 20), QStringLiteral("Example pending payment"), -2500);
    add(QDate(2027, 2, 3), QStringLiteral("Example February payment"), -1000);
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);

    QString failure;
    // First pass: tick two entries, leave a difference, and close.
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("reconcileDialog")) {
        failure = QStringLiteral("reconcile dialog did not open");
        if (dialog)
          dialog->reject();
        return;
      }
      auto *date = dialog->findChild<QDateEdit *>(QStringLiteral("reconcileStatementDate"));
      auto *ending = dialog->findChild<QLineEdit *>(QStringLiteral("reconcileStatementBalance"));
      auto *table = dialog->findChild<QTableWidget *>(QStringLiteral("reconcileEntries"));
      auto *finish = dialog->findChild<QPushButton *>(QStringLiteral("reconcileFinish"));
      auto *difference = dialog->findChild<QLabel *>(QStringLiteral("reconcileDifference"));
      date->setDate(QDate(2027, 1, 31));
      QCOMPARE(table->rowCount(), 3); // February entry is after the statement date
      QVERIFY(!finish->isEnabled());
      ending->setText(QStringLiteral("450.00"));
      QVERIFY(!finish->isEnabled()); // nothing ticked: difference is -$550.00
      table->item(0, 0)->setCheckState(Qt::Checked);
      table->item(1, 0)->setCheckState(Qt::Checked);
      QVERIFY(difference->text().contains(QStringLiteral("0.00")));
      QVERIFY(finish->isEnabled());
      ending->setText(QStringLiteral("450.01"));
      QVERIFY(!finish->isEnabled());
      QVERIFY(difference->text().contains(QStringLiteral("0.01")));
      dialog->findChild<QPushButton *>(QStringLiteral("reconcileClose"))->click();
    });
    w.reconcileAccount();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    auto rows = db.bankEntries(id);
    QVERIFY(rows.at(0).cleared && !rows.at(0).reconciled);
    QVERIFY(rows.at(1).cleared && !rows.at(1).reconciled);
    QVERIFY(!rows.at(2).cleared);
    QVERIFY(db.reconcileHistory(id).isEmpty());

    // Second pass: ticks are kept, finish at $0.00.
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("reconcileDialog")) {
        failure = QStringLiteral("reconcile dialog did not reopen");
        if (dialog)
          dialog->reject();
        return;
      }
      dialog->findChild<QDateEdit *>(QStringLiteral("reconcileStatementDate"))->setDate(QDate(2027, 1, 31));
      auto *table = dialog->findChild<QTableWidget *>(QStringLiteral("reconcileEntries"));
      QCOMPARE(table->item(0, 0)->checkState(), Qt::Checked);
      QCOMPARE(table->item(1, 0)->checkState(), Qt::Checked);
      QCOMPARE(table->item(2, 0)->checkState(), Qt::Unchecked);
      auto *finish = dialog->findChild<QPushButton *>(QStringLiteral("reconcileFinish"));
      QVERIFY(!finish->isEnabled());
      dialog->findChild<QLineEdit *>(QStringLiteral("reconcileStatementBalance"))->setText(QStringLiteral("450.00"));
      QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("reconcileStarting"))->text().contains(QStringLiteral("1,000.00")), true);
      QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("reconcileCleared"))->text().contains(QStringLiteral("450.00")));
      QVERIFY(finish->isEnabled());
      finish->click();
    });
    w.reconcileAccount();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    rows = db.bankEntries(id);
    QVERIFY(rows.at(0).reconciled);
    QVERIFY(rows.at(1).reconciled);
    QVERIFY(!rows.at(2).reconciled);
    QVERIFY(!rows.at(3).reconciled);
    const auto history = db.reconcileHistory(id);
    QCOMPARE(history.size(), 1);
    QCOMPARE(history.first().statementDate, QDate(2027, 1, 31));
    QCOMPARE(history.first().endingBalance, Cents(45000));

    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    QCOMPARE(table->item(1, 5)->text(), QStringLiteral("R"));
    QCOMPARE(table->item(2, 5)->text(), QStringLiteral("R"));
    QCOMPARE(table->item(3, 5)->text(), QString());

    // History dialog lists the finished reconcile.
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("reconcileHistoryDialog")) {
        failure = QStringLiteral("history dialog did not open");
        if (dialog)
          dialog->reject();
        return;
      }
      auto *list = dialog->findChild<QTableWidget *>(QStringLiteral("reconcileHistory"));
      QCOMPARE(list->rowCount(), 1);
      QCOMPARE(list->item(0, 0)->text(), QStringLiteral("2027-01-31"));
      QCOMPARE(list->item(0, 1)->text(), QStringLiteral("$450.00"));
      dialog->reject();
    });
    w.showReconcileHistory();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
  }

  void reconciledEntriesNeedConfirmationToEditOrDelete_data() {
    QTest::addColumn<bool>("edit");
    QTest::addColumn<bool>("confirm");
    QTest::newRow("edit cancelled") << true << false;
    QTest::newRow("edit confirmed") << true << true;
    QTest::newRow("delete cancelled") << false << false;
    QTest::newRow("delete confirmed") << false << true;
  }

  void reconciledEntriesNeedConfirmationToEditOrDelete() {
    QFETCH(bool, edit);
    QFETCH(bool, confirm);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2027, 1, 4);
    e.description = QStringLiteral("Example reconciled deposit");
    e.amount = 25000;
    e.cleared = true;
    e.reconciled = true;
    QVERIFY(db.addBankEntry(e));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    table->setCurrentCell(1, 0);

    QString failure;
    bool sawConfirmation = false;
    bool sawEditor = false;
    QTimer::singleShot(0, &w, [&] {
      auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (!box || box->objectName() != QLatin1String("reconciledConfirmDialog")) {
        failure = QStringLiteral("reconciled confirmation did not open");
        if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
          modal->reject();
        return;
      }
      sawConfirmation = true;
      const QString text = box->text() + QLatin1Char(' ') + box->informativeText();
      if (!text.contains(QStringLiteral("reconciled")) || !text.contains(QStringLiteral("statement")))
        failure = QStringLiteral("confirmation does not name the risk: ") + text;
      if (confirm) {
        auto *yes = box->findChild<QPushButton *>(QStringLiteral("reconciledConfirmYes"));
        yes->click();
      } else {
        box->button(QMessageBox::Cancel)->click();
      }
      if (edit && confirm) {
        QTimer::singleShot(0, &w, [&] {
          auto *editor = qobject_cast<BankEntryDialog *>(QApplication::activeModalWidget());
          if (!editor) {
            failure = QStringLiteral("editor did not open after confirmation");
            if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
              modal->reject();
            return;
          }
          sawEditor = true;
          auto *reconciled = editor->findChild<QCheckBox *>(QStringLiteral("entryReconciled"));
          if (reconciled->isEnabled())
            failure = QStringLiteral("Reconciled checkbox is editable");
          editor->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->setText(QStringLiteral("260.00"));
          QTest::keyClick(editor->findChild<QLineEdit *>(QStringLiteral("entryAmount")), Qt::Key_Return);
        });
      }
    });
    if (edit)
      w.editEntry();
    else
      w.deleteEntry();
    QTest::qWait(50);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(sawConfirmation);
    const auto rows = db.bankEntries(id);
    if (!confirm) {
      QCOMPARE(rows.size(), 1);
      QCOMPARE(rows.first().amount, Cents(25000));
    } else if (edit) {
      QVERIFY(sawEditor);
      QCOMPARE(rows.size(), 1);
      QCOMPARE(rows.first().amount, Cents(26000));
      QVERIFY(rows.first().reconciled);
    } else {
      QCOMPARE(rows.size(), 0);
    }
  }
  void reconcileScreenshots() {
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    if (shots.isEmpty())
      QSKIP("Set ZLEDGER_SCREENSHOT_DIR to save screenshots.");
    QDir().mkpath(shots);
    const auto original = theme::fontSize();
    theme::setFontSize(theme::FontSize::Medium);

    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});
    struct Row { QDate date; const char *type; const char *number; const char *desc; Cents amount; };
    const Row rows[] = {
        {QDate(2027, 1, 4), "deposit", "", "Example payroll deposit", 185000},
        {QDate(2027, 1, 5), "check", "1001", "Example landlord", -120000},
        {QDate(2027, 1, 8), "debit", "", "Example grocery store", -8432},
        {QDate(2027, 1, 12), "check", "1002", "Example electric utility", -14210},
        {QDate(2027, 1, 15), "deposit", "", "Example refund", 4599},
        {QDate(2027, 1, 22), "debit", "", "Example hardware store", -3675},
        {QDate(2027, 2, 2), "debit", "", "Example February purchase", -2000},
    };
    for (const auto &r : rows) {
      BankEntry e;
      e.accountId = id;
      e.date = r.date;
      e.type = QLatin1String(r.type);
      e.number = QLatin1String(r.number);
      e.description = QLatin1String(r.desc);
      e.amount = r.amount;
      QVERIFY(db.addBankEntry(e));
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);

    QString failure;
    auto shoot = [&](const QString &ending, const QList<int> &ticks, const QString &file, bool finish) {
      QTimer::singleShot(0, &w, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != QLatin1String("reconcileDialog")) {
          failure = QStringLiteral("reconcile dialog did not open");
          if (dialog)
            dialog->reject();
          return;
        }
        dialog->findChild<QDateEdit *>(QStringLiteral("reconcileStatementDate"))->setDate(QDate(2027, 1, 31));
        auto *table = dialog->findChild<QTableWidget *>(QStringLiteral("reconcileEntries"));
        for (int row : ticks)
          table->item(row, 0)->setCheckState(Qt::Checked);
        dialog->findChild<QLineEdit *>(QStringLiteral("reconcileStatementBalance"))->setText(ending);
        dialog->findChild<QTableWidget *>(QStringLiteral("reconcileEntries"))->setFocus();
        QTest::qWait(50);
        if (!dialog->grab().save(shots + QLatin1Char('/') + file))
          failure = QStringLiteral("could not save ") + file;
        if (finish)
          dialog->findChild<QPushButton *>(QStringLiteral("reconcileFinish"))->click();
        else
          dialog->reject();
      });
      w.reconcileAccount();
    };
    // Cleared: deposit, landlord, grocery. Cleared balance $3,065.68.
    shoot(QStringLiteral("3100.00"), {0, 1, 2}, QStringLiteral("reconcile-difference-medium.png"), false);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    // Tick the utility bill too: cleared balance $2,923.58.
    shoot(QStringLiteral("2923.58"), {3}, QStringLiteral("reconcile-balanced-medium.png"), true);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.reconcileHistory(id).size(), 1);
    {
      // Give the finished reconcile a fixed synthetic time for the screenshot.
      QSqlQuery q(db.db());
      q.prepare(QStringLiteral("UPDATE reconcile_history SET finished_at = ? WHERE account_id = ?"));
      q.addBindValue(QDateTime(QDate(2027, 2, 1), QTime(9, 30)).toSecsSinceEpoch());
      q.addBindValue(id);
      QVERIFY(q.exec());
    }

    // A second statement, reconciled in February.
    const auto entries = db.bankEntries(id);
    QVERIFY(db.setBankEntryCleared(entries.at(4).id, true));
    QVERIFY(db.setBankEntryCleared(entries.at(5).id, true));
    QVERIFY(db.finishReconcile(id, QDate(2027, 2, 28), 293282, {entries.at(4).id, entries.at(5).id},
                               QDateTime(QDate(2027, 3, 2), QTime(10, 15))));
    w.refresh();
    w.showAccount(id);
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("reconcileHistoryDialog")) {
        failure = QStringLiteral("history dialog did not open");
        if (dialog)
          dialog->reject();
        return;
      }
      QTest::qWait(50);
      if (!dialog->grab().save(shots + QStringLiteral("/reconcile-history-medium.png")))
        failure = QStringLiteral("could not save history screenshot");
      dialog->reject();
    });
    w.showReconcileHistory();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));

    QVERIFY(w.grab().save(shots + QStringLiteral("/bank-register-markers-medium.png")));
    theme::setFontSize(original);
  }

  void smartScrollFirstOpen_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollFirstOpen() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank, 0, false, bank)); // brokerage case opens before showing the window
    f.window->showAccount(f.account);
    if (!bank) {
      f.window->show();
      QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
    }
    scrolltest::settle();
    auto *t = f.table();
    QVERIFY(t);
    QCOMPARE(t->rowCount(), 301);
    QVERIFY(t->verticalScrollBar()->maximum() > 100);
    QCOMPARE(t->verticalScrollBar()->value(), t->verticalScrollBar()->maximum());
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 299"));
    QVERIFY(scrolltest::rowVisible(t, 300));
    QVERIFY(scrolltest::rowVisible(t, 300, t->columnCount() - 1));
    QCOMPARE(t->item(300, t->columnCount() - 1)->text(), formatCents(130000));
  }

  void smartScrollRestoresEachAccount_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollRestoresEachAccount() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank));
    f.window->showAccount(f.account);
    scrolltest::settle();
    auto *t = f.table();
    t->verticalScrollBar()->setValue(80);
    t->setCurrentCell(85, 0);
    t->selectRow(85);
    scrolltest::settle();
    const int firstScroll = t->verticalScrollBar()->value();
    const int firstHorizontal = t->horizontalScrollBar()->value();
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 84"));

    f.window->sidebar()->setCurrentRow(2);
    scrolltest::settle();
    t = f.table();
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Other entry 99"));
    t->verticalScrollBar()->setValue(30);
    t->setCurrentCell(35, 0);
    t->selectRow(35);
    const int secondScroll = t->verticalScrollBar()->value();

    f.window->sidebar()->setCurrentRow(1);
    scrolltest::settle();
    t = f.table();
    QCOMPARE(t->verticalScrollBar()->value(), firstScroll);
    QCOMPARE(t->horizontalScrollBar()->value(), firstHorizontal);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 84"));

    f.window->sidebar()->setCurrentRow(0);
    scrolltest::settle();
    f.window->refresh(); // background refresh must not lose remembered positions
    f.window->sidebar()->setCurrentRow(2);
    scrolltest::settle();
    QCOMPARE(f.table()->verticalScrollBar()->value(), secondScroll);
    QCOMPARE(scrolltest::selectedDescription(f.table()), QStringLiteral("Other entry 34"));

    f.window->sidebar()->setCurrentRow(1);
    scrolltest::settle();
    f.window->refresh();
    scrolltest::settle();
    QCOMPARE(f.table()->verticalScrollBar()->value(), firstScroll);
    QCOMPARE(scrolltest::selectedDescription(f.table()), QStringLiteral("Sample entry 84"));

    // A new window is a new session: nothing about the position was stored.
    MainWindow fresh(f.db, *f.quotes);
    fresh.resize(1200, 700);
    fresh.show();
    QVERIFY(QTest::qWaitForWindowExposed(&fresh));
    fresh.showAccount(f.account);
    scrolltest::settle();
    auto *ft = fresh.pages()->currentWidget()->findChild<QTableWidget *>();
    QVERIFY(ft);
    QCOMPARE(ft->verticalScrollBar()->value(), ft->verticalScrollBar()->maximum());
    QCOMPARE(scrolltest::selectedDescription(ft), QStringLiteral("Sample entry 299"));
  }

  void smartScrollSelectsAddedEntry_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollSelectsAddedEntry() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank));
    f.window->showAccount(f.account);
    scrolltest::settle();

    // Backdated insertion, while viewing the bottom.
    QVERIFY(f.saveDialog(true, f.start.addDays(40), QStringLiteral("Added middle entry")));
    auto *t = f.table();
    QCOMPARE(t->rowCount(), 302);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Added middle entry"));
    QVERIFY(t->currentRow() >= 40 && t->currentRow() <= 42);
    QVERIFY(scrolltest::rowVisible(t, t->currentRow()));

    // Newest insertion, while viewing an older page.
    t->verticalScrollBar()->setValue(10);
    QVERIFY(f.saveDialog(true, f.start.addDays(350), QStringLiteral("Added newest entry")));
    t = f.table();
    QCOMPARE(t->currentRow(), 302);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Added newest entry"));
    QVERIFY(scrolltest::rowVisible(t, 302));

    f.window->showSummary();
    f.window->showAccount(f.account);
    scrolltest::settle();
    QCOMPARE(scrolltest::selectedDescription(f.table()), QStringLiteral("Added newest entry"));
    QVERIFY(scrolltest::rowVisible(f.table(), 302));
  }

  void smartScrollFollowsEditedEntry_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollFollowsEditedEntry() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank));
    f.window->showAccount(f.account);
    scrolltest::settle();
    auto *t = f.table();
    t->verticalScrollBar()->setValue(140);
    t->setCurrentCell(151, 0);
    t->selectRow(151);
    scrolltest::settle();
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 150"));
    const int before = t->verticalScrollBar()->value();

    QVERIFY(f.saveDialog(false, f.start.addDays(150), QStringLiteral("Canceled edit"), true));
    t = f.table();
    QCOMPARE(t->verticalScrollBar()->value(), before);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 150"));

    QVERIFY(f.saveDialog(false, f.start.addDays(5), QStringLiteral("Moved earlier entry")));
    t = f.table();
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Moved earlier entry"));
    QVERIFY(t->currentRow() >= 5 && t->currentRow() <= 7);
    QVERIFY(scrolltest::rowVisible(t, t->currentRow()));

    QVERIFY(f.saveDialog(false, f.start.addDays(360), QStringLiteral("Moved later entry")));
    t = f.table();
    QCOMPARE(t->currentRow(), 300);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Moved later entry"));
    QVERIFY(scrolltest::rowVisible(t, 300));
  }

  void smartScrollKeyboardJumps_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollKeyboardJumps() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank));
    f.window->showAccount(f.account);
    f.window->activateWindow();
    scrolltest::settle();
    auto *t = f.table();
    t->setFocus();
    scrolltest::settle();

    QTest::keyClick(t, Qt::Key_Home, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(t->currentRow(), 1);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 0"));
    QCOMPARE(t->verticalScrollBar()->value(), 0);
    QVERIFY(scrolltest::rowVisible(t, 1));

    QTest::keyClick(t, Qt::Key_End, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(t->currentRow(), 300);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 299"));
    QCOMPARE(t->verticalScrollBar()->value(), t->verticalScrollBar()->maximum());
    QVERIFY(scrolltest::rowVisible(t, 300));
    QVERIFY(scrolltest::rowVisible(t, 300, t->columnCount() - 1));

    // The shortcuts also work when the sidebar has focus.
    f.window->sidebar()->setFocus();
    scrolltest::settle();
    QTest::keyClick(f.window->sidebar(), Qt::Key_Home, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(f.window->pages()->currentIndex(), 1);
    QCOMPARE(scrolltest::selectedDescription(f.table()), QStringLiteral("Sample entry 0"));
  }

  void smartScrollSkipsPreOpeningEntries_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollSkipsPreOpeningEntries() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank, 100));
    f.window->showAccount(f.account);
    f.window->activateWindow();
    scrolltest::settle();
    auto *t = f.table();
    QCOMPARE(t->property("openingRow").toInt(), 100);
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 299"));
    QCOMPARE(t->verticalScrollBar()->value(), t->verticalScrollBar()->maximum());
    QVERIFY(scrolltest::rowVisible(t, 300, t->columnCount() - 1));

    t->setFocus();
    QTest::keyClick(t, Qt::Key_Home, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(t->currentRow(), 101); // dated exactly on the opening date
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 100"));
    QVERIFY(scrolltest::rowVisible(t, 100));
    QVERIFY(scrolltest::rowVisible(t, 101));

    QTest::keyClick(t, Qt::Key_End, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(scrolltest::selectedDescription(t), QStringLiteral("Sample entry 299"));

    // Earlier entries remain available by manual scrolling.
    t->verticalScrollBar()->setValue(0);
    t->setCurrentCell(3, 0);
    t->selectRow(3);
    scrolltest::settle();
    f.window->showSummary();
    f.window->showAccount(f.account);
    scrolltest::settle();
    QCOMPARE(f.table()->verticalScrollBar()->value(), 0);
    QCOMPARE(scrolltest::selectedDescription(f.table()), QStringLiteral("Sample entry 3"));
  }

  void smartScrollWithNoCountedEntries_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }
  void smartScrollWithNoCountedEntries() {
    QFETCH(bool, bank);
    scrolltest::Fixture f;
    QVERIFY(f.init(bank, 0, true));
    f.window->showAccount(f.account);
    f.window->activateWindow();
    scrolltest::settle();
    auto *t = f.table();
    QCOMPARE(t->currentRow(), 300);
    QVERIFY(t->item(300, 0)->data(theme::kOpeningRole).toBool());
    QVERIFY(scrolltest::rowVisible(t, 300, t->columnCount() - 1));
    t->setFocus();
    QTest::keyClick(t, Qt::Key_Home, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(t->currentRow(), 300);
    QTest::keyClick(t, Qt::Key_End, Qt::ControlModifier);
    scrolltest::settle();
    QCOMPARE(t->currentRow(), 300);
  }


  void manualHoldingsSchema3To4() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("ledger.sqlite"));
    const QString password = QStringLiteral("synthetic test password");
    auto readAll = [](const QString &p) {
      QFile f(p);
      return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    qint64 first = 0, second = 0, buyId = 0;
    {
      Database db;
      db.attachEncryptedPath(path);
      AuthManager auth(db);
      QVERIFY(auth.setUp(password));
      QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
      first = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 100000, 0, QDate(2000, 1, 1)});
      second = *db.addAccount({0, QStringLiteral("Sample Pension"), AccountType::Brokerage, 50000, 1, QDate(2000, 1, 1)});
      BrokerageEntry e;
      e.accountId = first;
      e.date = QDate(2026, 3, 2);
      e.type = QStringLiteral("buy");
      e.description = QStringLiteral("Example purchase");
      e.symbol = QStringLiteral("ACME");
      e.shares = 2 * kSharesScale;
      e.costBasis = 20001;
      e.notes = QStringLiteral("synthetic note");
      buyId = *db.addBrokerageEntry(e);
      e.accountId = second;
      QVERIFY(db.addBrokerageEntry(e));
      e.symbol = QStringLiteral("BETA");
      QVERIFY(db.addBrokerageEntry(e));
      BrokerageEntry fee;
      fee.accountId = first;
      fee.date = QDate(2026, 3, 3);
      fee.type = QStringLiteral("fee");
      fee.costBasis = 125;
      QVERIFY(db.addBrokerageEntry(fee));
      const auto now = QDateTime::currentDateTimeUtc();
      FakeQuoteProvider fake;
      QuoteService quotes(db, fake);
      QVERIFY(quotes.storeQuote(Quote{QStringLiteral("ACME"), 1123000, now}, now));

      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("DROP INDEX brokerage_entries_security")));
      QVERIFY(q.exec(QStringLiteral("ALTER TABLE brokerage_entries DROP COLUMN security_id")));
      QVERIFY(q.exec(QStringLiteral("DROP TABLE securities")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 3")));
      q.finish();
      QCOMPARE(db.schemaVersion(), 3);
      QVERIFY(db.save(true));
      db.close();
    }
    const QByteArray original = readAll(path);
    const QString backup = path + QStringLiteral(".pre-schema-3.bak");
    QVERIFY(!QFile::exists(backup));
    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, password), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(readAll(backup), original);
      QVERIFY(!readAll(backup).contains("SQLite format 3"));
      QVERIFY(!readAll(backup).contains("ACME"));
      const auto all = db.securities();
      QCOMPARE(all.size(), 2);
      for (const auto &s : all) {
        QVERIFY(!s.manualPrice);
        QVERIFY(!s.isManual());
        QCOMPARE(s.name, s.ticker);
        QVERIFY(!s.manualPriceValue);
        QVERIFY(!s.manualPriceAsOf.isValid());
      }
      const auto a = db.brokerageEntries(first);
      const auto b = db.brokerageEntries(second);
      QCOMPARE(a.size(), 2);
      QCOMPARE(b.size(), 2);
      QCOMPARE(a[0].id, buyId);
      QCOMPARE(a[0].symbol, QStringLiteral("ACME"));
      QCOMPARE(a[0].shares, 2 * kSharesScale);
      QCOMPARE(a[0].costBasis, 20001);
      QCOMPARE(a[0].notes, QStringLiteral("synthetic note"));
      QCOMPARE(a[0].description, QStringLiteral("Example purchase"));
      QVERIFY(a[0].securityId > 0);
      QCOMPARE(a[0].securityId, b[0].securityId);
      QVERIFY(b[0].securityId != b[1].securityId);
      QCOMPARE(a[1].type, QStringLiteral("fee"));
      QCOMPARE(a[1].securityId, 0);
      QCOMPARE(a[1].costBasis, 125);
      FakeQuoteProvider fake;
      QuoteService quotes(db, fake);
      QCOMPARE(quotes.currentPrice(QStringLiteral("ACME"), QDateTime::currentDateTimeUtc()).price, 1123000);
      QCOMPARE(quotes.heldSymbols(), QStringList({QStringLiteral("ACME"), QStringLiteral("BETA")}));

      // A name-only holding created after the upgrade survives reopening.
      BrokerageEntry n;
      n.accountId = second;
      n.date = QDate(2026, 3, 4);
      n.type = QStringLiteral("buy");
      n.holdingName = QStringLiteral("Pension bond fund");
      n.shares = kSharesScale;
      n.costBasis = 1000;
      QVERIFY(db.addBrokerageEntry(n));
      db.close();
    }
    {
      Database db;
      QVERIFY(db.unlockEncrypted(path, password));
      QCOMPARE(db.securities().size(), 3);
      QCOMPARE(db.securities().last().name, QStringLiteral("Pension bond fund"));
      QVERIFY(db.securities().last().isManual());
      QCOMPARE(readAll(backup), original);
    }
  }

  void manualHoldingsNameOnly() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 id = *db.addAccount({0, QStringLiteral("Sample Pension"), AccountType::Brokerage, 100000, 0, QDate(2000, 1, 1)});
    CountingProvider provider;
    QuoteService quotes(db, provider);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);

    bool done = false;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      dialog->findChild<QLineEdit *>(QStringLiteral("entryHoldingName"))->setText(QStringLiteral("Pension bond fund"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryShares"))->setText(QStringLiteral("3"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryCost"))->setText(QStringLiteral("30.00"));
      QTest::keyClick(dialog->findChild<QLineEdit *>(QStringLiteral("entryShares")), Qt::Key_Return);
      dialog->reject();
      done = true;
    });
    w.newEntry();
    QVERIFY(done);
    QCOMPARE(db.brokerageEntries(id).size(), 1);
    const BrokerageEntry created = db.brokerageEntries(id).first();
    QVERIFY(created.symbol.isEmpty());
    QCOMPARE(created.holdingName, QStringLiteral("Pension bond fund"));
    QVERIFY(created.securityId > 0);

    QSqlQuery q(db.db());
    QVERIFY(q.exec(QStringLiteral("SELECT ticker, price_mode FROM securities")));
    QVERIFY(q.next());
    QVERIFY(q.value(0).isNull());
    QCOMPARE(q.value(1).toString(), QStringLiteral("manual"));
    q.finish();

    Security s = *db.security(created.securityId);
    s.manualPrice = false;
    QVERIFY(db.updateSecurity(s));
    QVERIFY(db.security(s.id)->isManual());

    HoldingDialog editor(*db.security(s.id));
    auto *check = editor.findChild<QCheckBox *>(QStringLiteral("holdingManual"));
    auto *ticker = editor.findChild<QLineEdit *>(QStringLiteral("holdingTicker"));
    QVERIFY(check->isChecked());
    QVERIFY(!check->isEnabled());
    QVERIFY(!check->toolTip().isEmpty());
    ticker->setText(QStringLiteral("sample"));
    QVERIFY(check->isEnabled());
    ticker->clear();
    QVERIFY(check->isChecked());
    QVERIFY(!check->isEnabled());

    // A second name-only holding is distinct; selling part of the first uses its own id.
    BrokerageEntry other = created;
    other.id = 0;
    other.securityId = 0;
    other.holdingName = QStringLiteral("Sample retirement fund");
    QVERIFY(db.addBrokerageEntry(other));
    BrokerageEntry sell = created;
    sell.id = 0;
    sell.type = QStringLiteral("sell");
    sell.shares = kSharesScale;
    sell.costBasis = 1000;
    QVERIFY(db.addBrokerageEntry(sell));
    Valuator v(db, quotes);
    const auto value = v.valueAccount(*db.account(id), QDateTime::currentDateTimeUtc());
    QCOMPARE(value.holdings.size(), 2);
    QCOMPARE(db.securities().size(), 2);
    QCOMPARE(value.holdings[0].position.securityId, created.securityId);
    QCOMPARE(value.holdings[0].position.shares, 2 * kSharesScale);
    QCOMPARE(value.holdings[1].position.label(), QStringLiteral("Sample retirement fund"));

    w.refresh();
    w.showAccount(id);
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("brokerageEntries"));
    QVERIFY(table);
    bool found = false;
    for (int r = 0; r < table->rowCount(); ++r)
      if (table->item(r, 3) && table->item(r, 3)->text() == QStringLiteral("Pension bond fund"))
        found = true;
    QVERIFY(found);
    QVERIFY(provider.requests().isEmpty());
  }

  void manualHoldingsRefreshAndTotals() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 id = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 100000, 0, QDate(2000, 1, 1)});
    auto buy = [&](const QString &symbol, const QString &name, SharesE6 shares, Cents cost) {
      BrokerageEntry e;
      e.accountId = id;
      e.date = QDate(2026, 3, 2);
      e.type = QStringLiteral("buy");
      e.symbol = symbol;
      e.holdingName = name;
      e.shares = shares;
      e.costBasis = cost;
      return db.addBrokerageEntry(e).has_value();
    };
    QVERIFY(buy("ACME", "", 1500000, 1500));
    QVERIFY(buy("BOND", "Sample bond", 3 * kSharesScale, 3000));
    QVERIFY(buy("", "Pension bond fund", 2500000, 2500));
    QVERIFY(buy("MISS", "", kSharesScale, 100));

    const QDateTime now = QDateTime::currentDateTimeUtc();
    CountingProvider provider;
    provider.fake.setQuote("ACME", 101100, now); // $10.11
    // The provider would also answer for the manual ticker, which must still not be asked.
    provider.fake.setQuote("BOND", 990000, now);
    QuoteService quotes(db, provider);
    QVERIFY(quotes.storeQuote(Quote{"BOND", 500000, now}, now));

    Valuator v(db, quotes);
    qint64 bondId = db.securityByTicker("BOND")->id;
    qint64 pensionId = 0;
    for (const auto &s : db.securities())
      if (!s.hasTicker())
        pensionId = s.id;
    QVERIFY(pensionId > 0);

    auto setManual = [&](qint64 sid, const QString &price, QDate date) {
      HoldingDialog d(*db.security(sid));
      d.findChild<QCheckBox *>("holdingManual")->setChecked(true);
      d.findChild<QLineEdit *>("holdingManualPrice")->setText(price);
      d.findChild<QDateEdit *>("holdingManualAsOf")->setDate(date);
      Security out;
      if (!d.collect(&out).isEmpty())
        return false;
      return db.updateSecurity(out);
    };
    QVERIFY(setManual(bondId, "12.34", QDate(2026, 2, 10)));
    QVERIFY(setManual(pensionId, "11.11", QDate(2026, 1, 5)));

    HoldingDialog bad(*db.security(bondId));
    Security ignored;
    for (const QString &text : {QStringLiteral("abc"), QStringLiteral("0"), QStringLiteral("-1.00")}) {
      bad.findChild<QLineEdit *>("holdingManualPrice")->setText(text);
      QVERIFY2(!bad.collect(&ignored).isEmpty(), qPrintable(text));
    }

    QCOMPARE(quotes.heldSymbols(), QStringList({"ACME", "MISS"}));
    QCOMPARE(quotes.manualHoldingCount(), 2);
    const RefreshReport report = quotes.refresh({"ACME", "BOND", "MISS"}, now);
    QCOMPARE(report.quotesUpdated, 1);
    QCOMPARE(report.manualSkipped, 1);
    QCOMPARE(report.quotesFailed, 1);
    QCOMPARE(provider.requests(), QStringList({"ACME", "MISS"}));
    for (const auto &h : provider.fake.historyRequests())
      QVERIFY(h.symbol != QStringLiteral("BOND"));
    QCOMPARE(report.errors.size(), 1);
    QVERIFY(report.errors.first().startsWith(QStringLiteral("MISS:")));
    QVERIFY(quotes.refreshFailure("BOND").isEmpty());
    QCOMPARE(quotes.currentPrice("BOND", now).price, 500000);

    const Summary sum = v.summary(now);
    const AccountValue &a = sum.accounts.first();
    QCOMPARE(a.holdings.size(), 4);
    // 1.5 * 10.11 = 15.165 -> $15.17; 3 * 12.34 = $37.02; 2.5 * 11.11 = 27.775 -> $27.78.
    QCOMPARE(a.holdings[0].marketValue, 1517);
    QCOMPARE(a.holdings[1].marketValue, 3702);
    QCOMPARE(a.holdings[2].marketValue, 2778);
    QCOMPARE(a.holdings[3].marketValue, 100); // missing quote carried at cost
    QCOMPARE(a.cash, 100000 - 1500 - 3000 - 2500 - 100);
    QCOMPARE(sum.total, 92900 + 1517 + 3702 + 2778 + 100);
    QCOMPARE(a.holdings[1].price.source, ResolvedPrice::Source::Manual);
    QCOMPARE(a.holdings[1].price.price, 123400);
    QCOMPARE(a.holdings[1].price.manualAsOf, QDate(2026, 2, 10));
    QCOMPARE(a.holdings[2].price.manualAsOf, QDate(2026, 1, 5));

    const SummaryQuoteStatus status = summaryQuoteStatus(sum, quotes, now);
    QCOMPARE(status.text, QStringLiteral("Quotes as of %1 — stale").arg(now.toLocalTime().toString("yyyy-MM-dd HH:mm")));
    QVERIFY(status.toolTip.contains("MISS"));
    QVERIFY(status.toolTip.contains("2 manual holdings"));
    // Remove the real failure: manual holdings alone must not mark the line stale.
    provider.fake.setQuote("MISS", 20000, now);
    QCOMPARE(quotes.refresh({"MISS"}, now).quotesUpdated, 1);
    const SummaryQuoteStatus fresh = summaryQuoteStatus(v.summary(now), quotes, now);
    QVERIFY(!fresh.stale);
    QCOMPARE(fresh.text, QStringLiteral("Quotes as of %1").arg(now.toLocalTime().toString("yyyy-MM-dd HH:mm")));

    // Switching back to automatic updates resumes quote requests.
    Security bond = *db.security(bondId);
    bond.manualPrice = false;
    QVERIFY(db.updateSecurity(bond));
    QCOMPARE(quotes.heldSymbols(), QStringList({"ACME", "BOND", "MISS"}));
    bond.ticker = QStringLiteral("acme");
    QVERIFY(!db.updateSecurity(bond));
    QCOMPARE(db.security(bondId)->ticker, QStringLiteral("BOND"));
  }

  void manualHoldingsUiMarkersAndSummary() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 id = *db.addAccount({0, QStringLiteral("Sample Retirement"), AccountType::Brokerage, 200000, 0, QDate(2000, 1, 1)});
    auto buy = [&](const QString &symbol, const QString &name, Cents cost) {
      BrokerageEntry e;
      e.accountId = id;
      e.date = QDate(2026, 3, 2);
      e.type = QStringLiteral("buy");
      e.symbol = symbol;
      e.holdingName = name;
      e.shares = 2 * kSharesScale;
      e.costBasis = cost;
      return db.addBrokerageEntry(e).value_or(0);
    };
    const qint64 priced = buy("", "Pension bond fund", 2000);
    QVERIFY(priced);
    QVERIFY(buy("", "Sample stable fund", 3000));
    QVERIFY(buy("", "Sample reserve fund", 0));

    CountingProvider provider;
    QuoteService quotes(db, provider);
    struct ResetFont {
      ~ResetFont() { theme::setFontSize(theme::FontSize::Medium); }
    } reset;
    theme::setFontSize(theme::FontSize::Medium);
    MainWindow w(db, quotes);
    w.resize(1400, 800);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);

    // Edit through Account > Holdings, saving with the dialog's Save button.
    bool edited = false;
    QTimer::singleShot(0, &w, [&] {
      auto *list = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!list)
        return;
      auto *table = list->findChild<QTableWidget *>("holdingsTable");
      if (!table) {
        list->reject();
        return;
      }
      table->selectRow(0);
      QTimer::singleShot(0, list, [&] {
        auto *editor = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!editor || editor == list) {
          list->reject();
          return;
        }
        editor->findChild<QLineEdit *>("holdingManualPrice")->setText("10.25");
        editor->findChild<QDateEdit *>("holdingManualAsOf")->setDate(QDate(2026, 3, 5));
        for (auto *button : editor->findChildren<QPushButton *>())
          if (button->text() == QStringLiteral("Save")) {
            button->click();
            edited = true;
            break;
          }
        if (editor->isVisible())
          editor->reject();
        list->accept();
      });
      list->findChild<QPushButton *>("editHoldingButton")->click();
    });
    w.editHoldings();
    QVERIFY(edited);
    const auto entries = db.brokerageEntries(id);
    QCOMPARE(db.security(entries[0].securityId)->manualPriceValue.value_or(0), 102500);
    QCOMPARE(entries[0].holdingManualPriceAsOf, QDate(2026, 3, 5));

    auto holdingsText = [&]() {
      auto *label = w.pages()->currentWidget()->findChild<QLabel *>(QStringLiteral("holdingsSummary"));
      return label ? label->text() : QString();
    };
    QString text = holdingsText();
    QVERIFY2(text.contains(QStringLiteral("Pension bond fund: 2 shares at 10.25 = $20.50 — manual, as of 2026-03-05")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("manual, no price yet (at cost)")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("price missing = — — manual, no price yet")), qPrintable(text));
    auto *label = w.pages()->currentWidget()->findChild<QLabel *>(QStringLiteral("holdingsSummary"));
    QVERIFY(label->toolTip().contains(QStringLiteral("2026-03-05")));
    // A fully unpriced holding is flagged incomplete; give it a price so the summary can be checked cleanly.
    Security reserve = *db.security(entries[2].securityId);
    reserve.manualPriceValue = 50000;
    reserve.manualPriceAsOf = QDate(2026, 3, 6);
    QVERIFY(db.updateSecurity(reserve));
    w.refresh();

    QAction *refreshAction = nullptr;
    for (auto *action : w.findChildren<QAction *>())
      if (action->text() == QStringLiteral("Refresh Quotes"))
        refreshAction = action;
    QVERIFY(refreshAction);
    refreshAction->trigger();
    QCOMPARE(w.statusBar()->currentMessage(), QStringLiteral("Quotes refreshed: 0 updated, 3 manual (skipped)"));

    w.showSummary();
    QCOMPARE(w.summaryQuoteLine()->text(), QStringLiteral("Manual prices only"));
    QVERIFY(!w.summaryQuoteLine()->property("stale").toBool());

    QVERIFY(buy("ACME", "Sample index fund", 4000));
    QVERIFY(buy("MISS", "", 1000));
    provider.fake.setQuote("ACME", 250000, QDateTime::currentDateTimeUtc());
    provider.fake.setQuote("BOND", 100000, QDateTime::currentDateTimeUtc());
    QVERIFY(buy("BOND", "Sample bond", 2000));
    Security bond = *db.securityByTicker("BOND");
    bond.manualPrice = true;
    bond.manualPriceValue = 100100;
    bond.manualPriceAsOf = QDate(2026, 3, 1);
    QVERIFY(db.updateSecurity(bond));
    QTRY_VERIFY(!w.quoteFetchRunning());

    const int before = provider.requests().size();
    QSignalSpy spy(&w, &MainWindow::quoteFetchFinished);
    refreshAction->trigger();
    QTRY_COMPARE(spy.count(), 1);
    QCOMPARE(w.statusBar()->currentMessage(),
             QStringLiteral("Quotes refreshed: 1 updated, 4 manual (skipped), 1 failed (MISS)"));
    QStringList requested = provider.requests().mid(before);
    requested.sort();
    QCOMPARE(requested, QStringList({"ACME", "MISS"}));

    w.prefetchSymbol("BOND");
    w.fetchSymbolsAsync({"BOND"});
    QVERIFY(!w.quoteFetchRunning());
    QVERIFY(!provider.requests().contains(QStringLiteral("BOND")));

    provider.fake.setQuote("MISS", 60000, QDateTime::currentDateTimeUtc());
    w.showAccount(id);
    refreshAction->trigger();
    QTRY_COMPARE(spy.count(), 2);
    QCOMPARE(w.statusBar()->currentMessage(), QStringLiteral("Quotes refreshed: 2 updated, 4 manual (skipped)"));

    const QString shots = qEnvironmentVariable("ZLEDGER_MANUAL_SCREENSHOT_DIR");
    if (!shots.isEmpty()) {
      QDir().mkpath(shots);
      w.resize(1500, 850);
      w.showAccount(id);
      QTest::qWait(50);
      QVERIFY(w.grab().save(shots + QStringLiteral("/holdings-list.png")));
      QVERIFY(w.grab().save(shots + QStringLiteral("/refresh-summary.png")));
      HoldingDialog editor(*db.security(entries[0].securityId), &w);
      editor.show();
      QVERIFY(QTest::qWaitForWindowExposed(&editor));
      QTest::qWait(50);
      QVERIFY(editor.grab().save(shots + QStringLiteral("/holding-editor.png")));
      editor.close();
    }
  }


  // ---- 0.7.1 register right-click menu ----
  void registerContextMenuSelectsRowAndListsItems_data() {
    QTest::addColumn<bool>("bank");
    QTest::newRow("bank") << true;
    QTest::newRow("brokerage") << false;
  }

  void registerContextMenuSelectsRowAndListsItems() {
    QFETCH(bool, bank);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Account"), bank ? AccountType::Bank : AccountType::Brokerage,
                                    100000, 0, QDate(2026, 12, 31)});
    for (int i = 0; i < 3; ++i) {
      if (bank) {
        BankEntry e;
        e.accountId = id;
        e.date = QDate(2027, 1, 4 + i);
        e.description = QStringLiteral("Example entry %1").arg(i);
        e.amount = -1234 - i;
        QVERIFY(db.addBankEntry(e));
      } else {
        BrokerageEntry e;
        e.accountId = id;
        e.date = QDate(2027, 1, 4 + i);
        e.type = QStringLiteral("interest");
        e.description = QStringLiteral("Example entry %1").arg(i);
        e.cashAmount = 1234 + i;
        QVERIFY(db.addBrokerageEntry(e));
      }
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(
        bank ? QStringLiteral("bankEntries") : QStringLiteral("brokerageEntries"));
    QVERIFY(table);
    // Select a different row first; the right-click must move the selection.
    table->setCurrentCell(1, 0);
    QCOMPARE(table->currentRow(), 1);

    QString failure;
    QString menuName;
    QStringList items;
    QStringList names;
    int rowWhileOpen = -1;
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) {
        failure = QStringLiteral("context menu did not open");
        return;
      }
      menuName = menu->objectName();
      for (auto *a : menu->actions()) {
        items << a->text();
        names << a->objectName();
      }
      rowWhileOpen = table->currentRow();
      if (table->selectionModel()->selectedRows().size() != 1 ||
          table->selectionModel()->selectedRows().first().row() != 3)
        failure = QStringLiteral("right-clicked row is not the only selected row");
      menu->close();
    });
    const QPoint pos = table->visualItemRect(table->item(3, 2)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QTest::qWait(20);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(menuName, QStringLiteral("registerContextMenu"));
    QCOMPARE(items, (QStringList{QStringLiteral("Edit Entry…"), QStringLiteral("Delete Entry…"),
                                 QStringLiteral("Duplicate Entry"), QString(),
                                 QStringLiteral("History…")}));
    QCOMPARE(names, (QStringList{QStringLiteral("registerEditEntry"), QStringLiteral("registerDeleteEntry"),
                                 QStringLiteral("registerDuplicateEntry"),
                                 QString(), QStringLiteral("registerHistory")}));
    QCOMPARE(rowWhileOpen, 3);
    QCOMPARE(table->currentRow(), 3);
  }

  void registerContextMenuEditAndDuplicate_data() {
    QTest::addColumn<bool>("bank");
    QTest::addColumn<bool>("duplicate");
    QTest::addColumn<bool>("save");
    QTest::newRow("bank edit") << true << false << false;
    QTest::newRow("bank duplicate cancel") << true << true << false;
    QTest::newRow("bank duplicate save") << true << true << true;
    QTest::newRow("brokerage edit") << false << false << false;
    QTest::newRow("brokerage duplicate cancel") << false << true << false;
    QTest::newRow("brokerage duplicate save") << false << true << true;
  }

  void registerContextMenuEditAndDuplicate() {
    QFETCH(bool, bank);
    QFETCH(bool, duplicate);
    QFETCH(bool, save);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Account"), bank ? AccountType::Bank : AccountType::Brokerage,
                                    100000, 0, QDate(2026, 12, 31)});
    qint64 sourceId = 0;
    if (bank) {
      BankEntry e;
      e.accountId = id;
      e.date = QDate(2027, 1, 5);
      e.type = QStringLiteral("check");
      e.number = QStringLiteral("1001");
      e.description = QStringLiteral("Example landlord");
      e.amount = -120055;
      e.category = QStringLiteral("Housing");
      e.notes = QStringLiteral("Example note");
      e.cleared = true;
      e.reconciled = true;
      e.transferId = 7;
      sourceId = *db.addBankEntry(e);
      BankEntry other;
      other.accountId = id;
      other.date = QDate(2027, 1, 6);
      other.description = QStringLiteral("Example other entry");
      other.amount = 500;
      QVERIFY(db.addBankEntry(other));
    } else {
      BrokerageEntry e;
      e.accountId = id;
      e.date = QDate(2027, 1, 5);
      e.type = QStringLiteral("buy");
      e.description = QStringLiteral("Example purchase");
      e.symbol = QStringLiteral("ACME");
      e.shares = 2500000;
      e.pricePerShare = 401200;
      e.costBasis = 100300;
      e.fees = 495;
      e.notes = QStringLiteral("Example note");
      sourceId = *db.addBrokerageEntry(e);
    }
    QVERIFY(sourceId != 0);
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(
        bank ? QStringLiteral("bankEntries") : QStringLiteral("brokerageEntries"));
    QVERIFY(table);
    int sourceRow = -1;
    for (int r = 0; r < table->rowCount(); ++r)
      if (table->item(r, 0)->data(Qt::UserRole + 10).toLongLong() == sourceId)
        sourceRow = r;
    QVERIFY(sourceRow >= 0);
    table->setCurrentCell(sourceRow == 0 ? 1 : 0, 0);

    const int bankBefore = db.bankEntries(id).size();
    const int brokerBefore = db.brokerageEntries(id).size();
    QString failure;
    QString title, date, description, amount, number, category, notes, symbol, shares, price, cost, fees;
    bool cleared = false, reconciled = false;
    QString transfer;
    bool dialogSeen = false;
    bool sawReconciledConfirm = false;
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) {
        failure = QStringLiteral("context menu did not open");
        return;
      }
      auto *chosen = menu->findChild<QAction *>(duplicate ? QStringLiteral("registerDuplicateEntry")
                                                          : QStringLiteral("registerEditEntry"));
      if (!chosen) {
        failure = QStringLiteral("context action missing");
        menu->close();
        return;
      }
      auto inspect = [&] {
        QWidget *modal = QApplication::activeModalWidget();
        auto *dialog = qobject_cast<QDialog *>(modal);
        if (!dialog) {
          failure = QStringLiteral("dialog did not open");
          return;
        }
        dialogSeen = true;
        title = dialog->windowTitle();
        auto text = [&](const char *name) {
          auto *edit = dialog->findChild<QLineEdit *>(QLatin1String(name));
          return edit ? edit->text() : QStringLiteral("<missing>");
        };
        date = dialog->findChild<QDateEdit *>(QStringLiteral("entryDate"))->date().toString(Qt::ISODate);
        description = text("entryDescription");
        notes = text("entryNotes");
        if (bank) {
          amount = text("entryAmount");
          number = text("entryNumber");
          category = text("entryCategory");
          transfer = text("entryTransfer");
          cleared = dialog->findChild<QCheckBox *>(QStringLiteral("entryCleared"))->isChecked();
          reconciled = dialog->findChild<QCheckBox *>(QStringLiteral("entryReconciled"))->isChecked();
        } else {
          symbol = text("entrySymbol");
          shares = text("entryShares");
          price = text("entryPrice");
          cost = text("entryCost");
          fees = text("entryFees");
        }
        if (duplicate && save) {
          // Press Save through the dialog's Save button.
          QPushButton *saveButton = nullptr;
          for (auto *b : dialog->findChildren<QPushButton *>())
            if (b->text().remove(QLatin1Char('&')) == QLatin1String("Save"))
              saveButton = b;
          if (!saveButton) {
            failure = QStringLiteral("Save button missing");
            dialog->reject();
            return;
          }
          saveButton->click();
        }
        if (duplicate && !save) {
          QPushButton *cancel = registertest::button(dialog, QStringLiteral("Cancel"));
          if (!cancel) {
            failure = QStringLiteral("Cancel button missing");
            dialog->reject();
            return;
          }
          cancel->click();
          return;
        }
        dialog->reject();
      };
      if (!duplicate && bank) {
        // Editing a reconciled entry first asks for confirmation.
        QTimer::singleShot(0, &w, [&] {
          auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
          if (!box || box->objectName() != QLatin1String("reconciledConfirmDialog")) {
            failure = QStringLiteral("reconciled confirmation did not open before editing");
            if (auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
              d->reject();
            return;
          }
          sawReconciledConfirm = true;
          QTimer::singleShot(0, &w, inspect);
          box->findChild<QPushButton *>(QStringLiteral("reconciledConfirmYes"))->click();
        });
      } else {
        QTimer::singleShot(0, &w, inspect);
      }
      chosen->trigger();
      menu->close();
    });
    const QPoint pos = table->visualItemRect(table->item(sourceRow, 2)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QTest::qWait(30);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(dialogSeen);
    QCOMPARE(description, bank ? QStringLiteral("Example landlord") : QStringLiteral("Example purchase"));
    if (!duplicate) {
      QCOMPARE(sawReconciledConfirm, bank);
      QCOMPARE(title, QStringLiteral("Edit Entry"));
      QCOMPARE(date, QStringLiteral("2027-01-05"));
      if (bank) {
        QVERIFY(cleared);
        QVERIFY(reconciled);
      }
      QCOMPARE(db.bankEntries(id).size(), bankBefore);
      QCOMPARE(db.brokerageEntries(id).size(), brokerBefore);
      return;
    }
    QCOMPARE(title, QStringLiteral("New Entry"));
    QCOMPARE(date, QDate::currentDate().toString(Qt::ISODate));
    QCOMPARE(notes, QStringLiteral("Example note"));
    if (bank) {
      QCOMPARE(amount, QStringLiteral("-1,200.55"));
      QCOMPARE(number, QStringLiteral("1001"));
      QCOMPARE(category, QStringLiteral("Housing"));
      QVERIFY(!cleared);
      QVERIFY(!reconciled);
      QCOMPARE(transfer, QString());
    } else {
      QCOMPARE(symbol, QStringLiteral("ACME"));
      QCOMPARE(shares, QStringLiteral("2.5"));
      QCOMPARE(price, QStringLiteral("40.12"));
      QCOMPARE(cost, QStringLiteral("1,003.00"));
      QCOMPARE(fees, QStringLiteral("4.95"));
    }
    if (!save) {
      QCOMPARE(db.bankEntries(id).size(), bankBefore);
      QCOMPARE(db.brokerageEntries(id).size(), brokerBefore);
      return;
    }
    if (bank) {
      const auto rows = db.bankEntries(id);
      QCOMPARE(rows.size(), bankBefore + 1);
      int copies = 0;
      for (const auto &e : rows) {
        if (e.id == sourceId) {
          QCOMPARE(e.amount, Cents(-120055));
          QVERIFY(e.reconciled);
          continue;
        }
        if (e.description == QLatin1String("Example landlord")) {
          ++copies;
          QCOMPARE(e.amount, Cents(-120055));
          QCOMPARE(e.date, QDate::currentDate());
          QCOMPARE(e.number, QStringLiteral("1001"));
          QCOMPARE(e.category, QStringLiteral("Housing"));
          QVERIFY(!e.cleared);
          QVERIFY(!e.reconciled);
          QVERIFY(!e.transferId.has_value());
        }
      }
      QCOMPARE(copies, 1);
    } else {
      const auto rows = db.brokerageEntries(id);
      QCOMPARE(rows.size(), brokerBefore + 1);
      int copies = 0;
      for (const auto &e : rows) {
        if (e.id == sourceId)
          continue;
        ++copies;
        QCOMPARE(e.date, QDate::currentDate());
        QCOMPARE(e.type, QStringLiteral("buy"));
        QCOMPARE(e.symbol, QStringLiteral("ACME"));
        QCOMPARE(e.shares, SharesE6(2500000));
        QVERIFY(e.pricePerShare && *e.pricePerShare == PriceE4(401200));
        QCOMPARE(e.costBasis, Cents(100300));
        QCOMPARE(e.fees, Cents(495));
        const auto source = rows.at(0).id == sourceId ? rows.at(0) : rows.at(1);
        QCOMPARE(e.securityId, source.securityId);
      }
      QCOMPARE(copies, 1);
    }
  }

  void registerContextMenuDeleteGoesThroughConfirmation_data() {
    QTest::addColumn<bool>("reconciled");
    QTest::addColumn<bool>("confirm");
    QTest::newRow("plain cancel") << false << false;
    QTest::newRow("plain confirm") << false << true;
    QTest::newRow("reconciled cancel") << true << false;
    QTest::newRow("reconciled confirm") << true << true;
  }

  void registerContextMenuDeleteGoesThroughConfirmation() {
    QFETCH(bool, reconciled);
    QFETCH(bool, confirm);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2027, 1, 4);
    e.description = QStringLiteral("Example deposit");
    e.amount = 25000;
    e.cleared = reconciled;
    e.reconciled = reconciled;
    QVERIFY(db.addBankEntry(e));
    BankEntry keep;
    keep.accountId = id;
    keep.date = QDate(2027, 1, 5);
    keep.description = QStringLiteral("Example other entry");
    keep.amount = 100;
    QVERIFY(db.addBankEntry(keep));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    table->setCurrentCell(2, 0); // the other entry; right-click must retarget

    QString failure;
    bool sawConfirmation = false;
    QString confirmText;
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      auto *chosen = menu ? menu->findChild<QAction *>(QStringLiteral("registerDeleteEntry")) : nullptr;
      if (!chosen) {
        failure = QStringLiteral("delete action missing");
        if (menu)
          menu->close();
        return;
      }
      QTimer::singleShot(0, &w, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) {
          failure = QStringLiteral("delete confirmation did not open");
          if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
            modal->reject();
          return;
        }
        sawConfirmation = true;
        confirmText = box->objectName() + QLatin1Char('|') + box->text() + QLatin1Char(' ') + box->informativeText();
        if (reconciled) {
          if (box->objectName() != QLatin1String("reconciledConfirmDialog"))
            failure = QStringLiteral("reconciled warning missing: ") + confirmText;
          if (confirm)
            box->findChild<QPushButton *>(QStringLiteral("reconciledConfirmYes"))->click();
          else
            box->button(QMessageBox::Cancel)->click();
        } else {
          if (!box->text().contains(QStringLiteral("Delete the selected entry?")))
            failure = QStringLiteral("unexpected confirmation: ") + confirmText;
          box->button(confirm ? QMessageBox::Yes : QMessageBox::No)->click();
        }
      });
      chosen->trigger();
      menu->close();
    });
    const QPoint pos = table->visualItemRect(table->item(1, 3)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QTest::qWait(30);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(sawConfirmation);
    const auto rows = db.bankEntries(id);
    QCOMPARE(rows.size(), confirm ? 1 : 2);
    if (confirm)
      QCOMPARE(rows.first().description, QStringLiteral("Example other entry"));
  }

  void registerContextMenuHiddenOnOpeningRowAndEmptySpace_data() {
    registerContextMenuSelectsRowAndListsItems_data();
  }

  void registerContextMenuHiddenOnOpeningRowAndEmptySpace() {
    QFETCH(bool, bank);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Account"), bank ? AccountType::Bank : AccountType::Brokerage,
                                    100000, 0, QDate(2026, 12, 31)});
    for (int i = 0; i < 2; ++i) {
      if (bank) {
        BankEntry e;
        e.accountId = id;
        e.date = QDate(2027, 1, 4 + i);
        e.description = QStringLiteral("Example entry %1").arg(i);
        e.amount = -100;
        QVERIFY(db.addBankEntry(e));
      } else {
        BrokerageEntry e;
        e.accountId = id;
        e.date = QDate(2027, 1, 4 + i);
        e.type = QStringLiteral("interest");
        e.description = QStringLiteral("Example entry %1").arg(i);
        e.cashAmount = 100;
        QVERIFY(db.addBrokerageEntry(e));
      }
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(
        bank ? QStringLiteral("bankEntries") : QStringLiteral("brokerageEntries"));
    QVERIFY(table);
    const int opening = table->property("openingRow").toInt();
    QCOMPARE(opening, 0);
    QVERIFY(table->item(opening, 0)->data(theme::kOpeningRole).toBool());
    table->setCurrentCell(2, 0);

    // Returns whether a menu opened. The right-click itself is synchronous when
    // a menu opens because the menu runs its own event loop.
    auto popupSeen = [&](const QPoint &pos) {
      bool seen = false;
      QTimer timer;
      timer.setSingleShot(true);
      QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        if (auto *popup = QApplication::activePopupWidget()) {
          seen = true;
          popup->close();
        }
      });
      timer.start(0);
      registertest::sendRightClick(table, pos);
      timer.stop();
      if (QApplication::activePopupWidget()) {
        seen = true;
        QApplication::activePopupWidget()->close();
      }
      return seen;
    };

    QVERIFY2(!popupSeen(table->visualItemRect(table->item(opening, 1)).center()), "menu opened on the opening-balance row");
    QCOMPARE(table->currentRow(), opening); // the right-click still selects the row
    const QRect last = table->visualItemRect(table->item(table->rowCount() - 1, 0));
    const QPoint empty(last.center().x(), last.bottom() + 40);
    QVERIFY(empty.y() < table->viewport()->height());
    QVERIFY(!table->itemAt(empty));
    QVERIFY2(!popupSeen(empty), "menu opened on empty space");
    QCOMPARE(table->currentRow(), opening); // empty space leaves the selection alone
    QApplication::processEvents();
    QVERIFY(!QApplication::activePopupWidget());
    QCOMPARE(table->currentRow(), opening);
    // Sanity: an entry row does open the menu.
    QVERIFY(popupSeen(table->visualItemRect(table->item(1, 2)).center()));
    QCOMPARE(table->currentRow(), 1);
  }

  void registerContextMenuKeyboardActivation() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2027, 1, 4);
    e.description = QStringLiteral("Example entry");
    e.amount = -1999;
    QVERIFY(db.addBankEntry(e));
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    table->setCurrentCell(1, 0);

    int dialogs = 0;
    QString title;
    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) {
        failure = QStringLiteral("context menu did not open");
        return;
      }
      menu->setActiveAction(menu->findChild<QAction *>(QStringLiteral("registerDuplicateEntry")));
      QTimer::singleShot(0, &w, [&] {
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
          ++dialogs;
          title = dialog->windowTitle();
          dialog->reject();
        }
      });
      QTest::keyClick(menu, Qt::Key_Return);
      if (auto *popup = QApplication::activePopupWidget())
        popup->close();
    });
    const QPoint pos(-1, -1);
    QContextMenuEvent event(QContextMenuEvent::Keyboard, pos, table->viewport()->mapToGlobal(QPoint(10, 10)));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QApplication::processEvents();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(dialogs, 1);
    QCOMPARE(title, QStringLiteral("New Entry"));
    QCOMPARE(db.bankEntries(id).size(), 1);
  }

  void registerContextMenuScreenshot() {
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    if (shots.isEmpty())
      QSKIP("Set ZLEDGER_SCREENSHOT_DIR to save screenshots.");
    QDir().mkpath(shots);
    const auto original = theme::fontSize();
    theme::setFontSize(theme::FontSize::Medium);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});
    struct Row { QDate date; const char *type; const char *number; const char *desc; Cents amount; };
    const Row rows[] = {
        {QDate(2027, 1, 4), "deposit", "", "Example payroll deposit", 185000},
        {QDate(2027, 1, 5), "check", "1001", "Example landlord", -120000},
        {QDate(2027, 1, 8), "debit", "", "Example grocery store", -8432},
        {QDate(2027, 1, 12), "check", "1002", "Example electric utility", -14210},
        {QDate(2027, 1, 15), "deposit", "", "Example refund", 4599},
    };
    for (const auto &r : rows) {
      BankEntry e;
      e.accountId = id;
      e.date = r.date;
      e.type = QLatin1String(r.type);
      e.number = QLatin1String(r.number);
      e.description = QLatin1String(r.desc);
      e.amount = r.amount;
      QVERIFY(db.addBankEntry(e));
    }
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.resize(1200, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) {
        failure = QStringLiteral("context menu did not open");
        return;
      }
      QTest::qWait(80);
      if (table->currentRow() != 3) {
        failure = QStringLiteral("right-clicked row is not selected");
        menu->close();
        return;
      }
      QImage image(w.size() * w.devicePixelRatioF(), QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(w.devicePixelRatioF());
      image.fill(Qt::transparent);
      w.render(&image);
      QPainter painter(&image);
      painter.drawImage(QPointF(menu->mapToGlobal(QPoint(0, 0)) - w.mapToGlobal(QPoint(0, 0))), menu->grab().toImage());
      painter.end();
      if (!image.save(shots + QStringLiteral("/register-context-menu-medium.png")))
        failure = QStringLiteral("could not save screenshot");
      menu->close();
    });
    const QPoint pos = table->visualItemRect(table->item(3, 3)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    theme::setFontSize(original);
  }



  // ---- 0.8.0 entry edit history ----
  void entryHistoryMenusAndDialogs() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    BankEntry e;
    e.accountId = id;
    e.date = QDate(2027, 1, 5);
    e.description = QStringLiteral("Example landlord");
    e.amount = -120000;
    const qint64 eid = *db.addBankEntry(e);
    BankEntry edited = *db.bankEntry(eid);
    edited.amount = -120055;
    edited.description = QStringLiteral("Example landlord rent");
    QVERIFY(db.updateBankEntry(edited));
    edited = *db.bankEntry(eid);
    edited.notes = QStringLiteral("Example note");
    QVERIFY(db.updateBankEntry(edited));
    BankEntry gone;
    gone.accountId = id;
    gone.date = QDate(2027, 1, 8);
    gone.description = QStringLiteral("Example grocery store");
    gone.amount = -8432;
    const qint64 gid = *db.addBankEntry(gone);
    QVERIFY(db.deleteBankEntry(gid));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();

    auto *menuHistory = w.findChild<QAction *>(QStringLiteral("entryHistoryAction"));
    QVERIFY(menuHistory);
    QCOMPARE(menuHistory->text(), QStringLiteral("&History…"));
    auto *deletedAction = w.findChild<QAction *>(QStringLiteral("deletedEntriesAction"));
    QVERIFY(deletedAction);
    QCOMPARE(deletedAction->text(), QStringLiteral("&Deleted Entries…"));
    QVERIFY(deletedAction->isEnabled());

    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    int row = -1;
    for (int r = 0; r < table->rowCount(); ++r)
      if (table->item(r, 0)->data(Qt::UserRole + 10).toLongLong() == eid)
        row = r;
    QVERIFY(row >= 0);
    table->setCurrentCell(row, 0);
    QVERIFY(menuHistory->isEnabled());

    // Entry > History…
    QString failure;
    QStringList lines;
    QString note;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("entryHistoryDialog")) {
        failure = QStringLiteral("history dialog did not open");
        if (dialog)
          dialog->reject();
        return;
      }
      auto *h = dialog->findChild<QTableWidget *>(QStringLiteral("entryHistory"));
      note = dialog->findChild<QLabel *>(QStringLiteral("entryHistoryNote"))->text();
      for (int r = 0; h && r < h->rowCount(); ++r)
        lines << h->item(r, 1)->text() + QStringLiteral(" | ") + h->item(r, 2)->text();
      dialog->accept();
    });
    menuHistory->trigger();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(0), QStringLiteral("Edited | Notes: (blank) → Example note"));
    QCOMPARE(lines.at(1), QStringLiteral("Edited | Description: Example landlord → Example landlord rent\n"
                                         "Amount: -$1,200.00 → -$1,200.55"));
    QVERIFY(note.startsWith(QStringLiteral("2 recorded changes")));

    // Right-click menu > History…
    lines.clear();
    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      auto *chosen = menu ? menu->findChild<QAction *>(QStringLiteral("registerHistory")) : nullptr;
      if (!chosen) {
        failure = QStringLiteral("context menu has no History…");
        if (menu)
          menu->close();
        return;
      }
      QTimer::singleShot(0, &w, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != QLatin1String("entryHistoryDialog")) {
          failure = QStringLiteral("history dialog did not open from the context menu");
          if (dialog)
            dialog->reject();
          return;
        }
        auto *h = dialog->findChild<QTableWidget *>(QStringLiteral("entryHistory"));
        for (int r = 0; h && r < h->rowCount(); ++r)
          lines << h->item(r, 2)->text();
        dialog->accept();
      });
      chosen->trigger();
    });
    const QPoint pos = table->visualItemRect(table->item(row, 2)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QTest::qWait(50);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(lines.size(), 2);

    // An entry created before any change: "No changes recorded".
    BankEntry fresh;
    fresh.accountId = id;
    fresh.date = QDate(2027, 1, 9);
    fresh.description = QStringLiteral("Example refund");
    fresh.amount = 4599;
    const qint64 fid = *db.addBankEntry(fresh);
    w.refresh();
    w.showAccount(id);
    scrolltest::settle();
    table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    bool foundFresh = false;
    for (int r = 0; r < table->rowCount(); ++r)
      if (table->item(r, 0)->data(Qt::UserRole + 10).toLongLong() == fid) {
        table->setCurrentCell(r, 0);
        foundFresh = true;
      }
    QVERIFY(foundFresh);
    note.clear();
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog) {
        failure = QStringLiteral("history dialog did not open");
        return;
      }
      note = dialog->findChild<QLabel *>(QStringLiteral("entryHistoryNote"))->text();
      QCOMPARE(dialog->findChild<QTableWidget *>(QStringLiteral("entryHistory"))->rowCount(), 0);
      dialog->accept();
    });
    menuHistory->trigger();
    QCOMPARE(note, QStringLiteral("No changes recorded."));

    // Account > Deleted Entries…
    QStringList deletedRow;
    QStringList deletedHistory;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != QLatin1String("deletedEntriesDialog")) {
        failure = QStringLiteral("deleted entries dialog did not open");
        if (dialog)
          dialog->reject();
        return;
      }
      auto *d = dialog->findChild<QTableWidget *>(QStringLiteral("deletedEntries"));
      if (!d || d->rowCount() != 1) {
        failure = QStringLiteral("deleted entries list is wrong");
        dialog->reject();
        return;
      }
      for (int c = 0; c < 3; ++c)
        deletedRow << d->item(0, c)->text();
      QVERIFY(!d->item(0, 3)->text().isEmpty());
      auto *button = dialog->findChild<QPushButton *>(QStringLiteral("deletedEntryHistoryButton"));
      QTimer::singleShot(0, &w, [&] {
        auto *hd = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!hd || hd->objectName() != QLatin1String("entryHistoryDialog")) {
          failure = QStringLiteral("deleted entry history did not open");
          if (hd && hd != dialog)
            hd->reject();
          return;
        }
        auto *h = hd->findChild<QTableWidget *>(QStringLiteral("entryHistory"));
        for (int r = 0; h && r < h->rowCount(); ++r)
          deletedHistory << h->item(r, 1)->text() + QStringLiteral(" | ") + h->item(r, 2)->text();
        hd->accept();
      });
      button->click();
      dialog->accept();
    });
    deletedAction->trigger();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(deletedRow, (QStringList{QStringLiteral("2027-01-08"), QStringLiteral("Example grocery store"),
                                      QStringLiteral("-$84.32")}));
    QCOMPARE(deletedHistory.size(), 1);
    QVERIFY(deletedHistory.first().startsWith(QStringLiteral("Deleted | Date: 2027-01-08\n")));
    QVERIFY(deletedHistory.first().contains(QStringLiteral("Amount: -$84.32")));
    // Balances ignore the deleted entry and its history.
    QCOMPARE(bankBalance(*db.account(id), db.bankEntries(id)), 100000 - 120055 + 4599);
  }


  void entryHistoryScreenshots() {
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    if (shots.isEmpty())
      QSKIP("Set ZLEDGER_SCREENSHOT_DIR to save screenshots.");
    QDir().mkpath(shots);
    const auto original = theme::fontSize();
    theme::setFontSize(theme::FontSize::Medium);
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const auto id = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, QDate(2026, 12, 31)});
    struct Row { QDate date; const char *type; const char *number; const char *desc; Cents amount; };
    const Row rows[] = {
        {QDate(2027, 1, 4), "deposit", "", "Example payroll deposit", 185000},
        {QDate(2027, 1, 5), "check", "1001", "Example landlord", -120000},
        {QDate(2027, 1, 8), "debit", "", "Example grocery store", -8432},
        {QDate(2027, 1, 12), "check", "1002", "Example electric utility", -14210},
        {QDate(2027, 1, 15), "deposit", "", "Example refund", 4599},
    };
    QVector<qint64> ids;
    for (const auto &r : rows) {
      BankEntry e;
      e.accountId = id;
      e.date = r.date;
      e.type = QLatin1String(r.type);
      e.number = QLatin1String(r.number);
      e.description = QLatin1String(r.desc);
      e.amount = r.amount;
      ids << *db.addBankEntry(e);
    }
    BankEntry e = *db.bankEntry(ids[2]);
    e.amount = -8342;
    QVERIFY(db.updateBankEntry(e));
    e = *db.bankEntry(ids[2]);
    e.description = QStringLiteral("Example grocery market");
    e.notes = QStringLiteral("Receipt checked");
    QVERIFY(db.updateBankEntry(e));
    QVERIFY(db.deleteBankEntry(ids[3]));
    QVERIFY(db.deleteBankEntry(ids[4]));

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.resize(1200, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(id);
    scrolltest::settle();
    auto *table = w.pages()->currentWidget()->findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    int row = -1;
    for (int r = 0; r < table->rowCount(); ++r)
      if (table->item(r, 0)->data(Qt::UserRole + 10).toLongLong() == ids[2])
        row = r;
    QVERIFY(row >= 0);
    table->setCurrentCell(row, 0);

    QString failure;
    auto shootDialog = [&](const QString &name, const QString &objectName) {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog || dialog->objectName() != objectName) {
        failure = QStringLiteral("dialog did not open: ") + objectName;
        if (dialog)
          dialog->reject();
        return;
      }
      QTest::qWait(80);
      if (!dialog->grab().save(shots + QStringLiteral("/") + name))
        failure = QStringLiteral("could not save ") + name;
      dialog->accept();
    };
    QTimer::singleShot(0, &w, [&] { shootDialog(QStringLiteral("entry-history-medium.png"), QStringLiteral("entryHistoryDialog")); });
    w.findChild<QAction *>(QStringLiteral("entryHistoryAction"))->trigger();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));

    QTimer::singleShot(0, &w, [&] {
      shootDialog(QStringLiteral("deleted-entries-medium.png"), QStringLiteral("deletedEntriesDialog"));
    });
    w.findChild<QAction *>(QStringLiteral("deletedEntriesAction"))->trigger();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));

    QTimer::singleShot(0, &w, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) {
        failure = QStringLiteral("context menu did not open");
        return;
      }
      QTest::qWait(80);
      QImage image(w.size() * w.devicePixelRatioF(), QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(w.devicePixelRatioF());
      image.fill(Qt::transparent);
      w.render(&image);
      QPainter painter(&image);
      painter.drawImage(QPointF(menu->mapToGlobal(QPoint(0, 0)) - w.mapToGlobal(QPoint(0, 0))), menu->grab().toImage());
      painter.end();
      if (!image.save(shots + QStringLiteral("/register-context-menu-history-medium.png")))
        failure = QStringLiteral("could not save menu screenshot");
      menu->close();
    });
    const QPoint pos = table->visualItemRect(table->item(row, 3)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, table->viewport()->mapToGlobal(pos));
    QCoreApplication::sendEvent(table->viewport(), &event);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    theme::setFontSize(original);
  }

  // ---- 0.9.0 credit card accounts ----
  void creditCardNewAndEditAccount() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, QDate(2026, 12, 31)});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));

    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!d || d->objectName() != QLatin1String("accountDialog")) {
        failure = QStringLiteral("new account dialog did not open");
        if (d)
          d->reject();
        return;
      }
      auto *type = d->findChild<QComboBox *>(QStringLiteral("accountType"));
      QStringList types;
      for (int i = 0; i < type->count(); ++i)
        types << type->itemText(i);
      if (types != QStringList{QStringLiteral("Bank"), QStringLiteral("Brokerage"), QStringLiteral("Credit Card")})
        failure = QStringLiteral("unexpected account types: ") + types.join(QLatin1Char(','));
      type->setCurrentIndex(type->findText(QStringLiteral("Credit Card")));
      auto *balance = d->findChild<QLineEdit *>(QStringLiteral("startingBalance"));
      if (!cardtest::hasLabel(d, QStringLiteral("Amount owed:")))
        failure = QStringLiteral("credit card balance is not labeled Amount owed");
      d->findChild<QLineEdit *>(QStringLiteral("accountName"))->setText(QStringLiteral("Example Card"));
      balance->setText(QStringLiteral("1234.56"));
      d->findChild<QDateEdit *>(QStringLiteral("openingDate"))->setDate(QDate(2026, 12, 31));
      cardtest::shoot(d, QStringLiteral("new-account-credit-card.png"), failure);
      d->findChild<QPushButton *>(QStringLiteral("saveButton"))->click();
      if (d->isVisible()) {
        failure = QStringLiteral("new account was not saved");
        d->reject();
      }
    });
    w.newAccount();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.accounts().size(), 2);
    const Account card = db.accounts().at(1);
    QCOMPARE(card.type, AccountType::CreditCard);
    QCOMPARE(card.startingBalance, 123456);
    QCOMPARE(card.openingDate, QDate(2026, 12, 31));
    QCOMPARE(db.account(bank)->type, AccountType::Bank);
    auto *table = cardtest::table(w);
    QVERIFY(table);
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 7)->text(), QStringLiteral("Owed $1,234.56"));

    // Edit an empty card: it stays a card, and can be changed while empty.
    auto editAccount = [&](bool expectLocked, const QString &newType) {
      QTimer::singleShot(0, &w, [&, expectLocked, newType] {
        auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!d) {
          failure = QStringLiteral("edit account dialog did not open");
          return;
        }
        auto *type = d->findChild<QComboBox *>(QStringLiteral("accountType"));
        if (type->currentText() != QLatin1String("Credit Card"))
          failure = QStringLiteral("edit dialog shows ") + type->currentText();
        if (type->isEnabled() == expectLocked)
          failure = QStringLiteral("unexpected account type lock");
        if (!newType.isEmpty())
          type->setCurrentIndex(type->findText(newType));
        d->findChild<QPushButton *>(QStringLiteral("saveButton"))->click();
      });
      w.showAccount(card.id);
      w.editAccount();
    };
    editAccount(false, QString());
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.account(card.id)->type, AccountType::CreditCard);

    BankEntry e;
    e.accountId = card.id;
    e.date = QDate(2027, 1, 2);
    e.type = QStringLiteral("charge");
    e.amount = 100;
    QVERIFY(db.addBankEntry(e));
    w.refresh();
    editAccount(true, QString());
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(db.account(card.id)->type, AccountType::CreditCard);
  }

  void creditCardRegisterAndActions() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const QDate opening(2026, 12, 31);
    const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250000, 0, opening});
    const qint64 card = *db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 100000, 0, opening});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.resize(1440, 800);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(card);
    scrolltest::settle();
    QVERIFY(w.findChild<QAction *>(QStringLiteral("reconcileAction"))->isEnabled());
    QVERIFY(!w.findChild<QAction *>(QStringLiteral("holdingsAction"))->isEnabled());

    QString failure;
    struct Row { int day; const char *kind; const char *amount; const char *description; const char *transfer; };
    const Row rows[] = {
        {3, "Charge", "245.10", "Example grocery store", ""},
        {5, "Payment", "500.00", "Payment from checking", "1"},
        {7, "Refund", "20.54", "Example returned item", ""},
        {9, "Fee/Interest", "10.00", "Example monthly fee", ""},
    };
    for (const Row &r : rows) {
      QTimer::singleShot(0, &w, [&, r] {
        auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!d || d->objectName() != QLatin1String("creditCardEntryDialog")) {
          failure = QStringLiteral("credit card entry dialog did not open");
          if (d)
            d->reject();
          return;
        }
        auto *kind = d->findChild<QComboBox *>(QStringLiteral("entryKind"));
        auto *amount = d->findChild<QLineEdit *>(QStringLiteral("entryAmount"));
        kind->setCurrentIndex(kind->findText(QString::fromLatin1(r.kind)));
        d->findChild<QDateEdit *>(QStringLiteral("entryDate"))->setDate(QDate(2027, 1, r.day));
        d->findChild<QLineEdit *>(QStringLiteral("entryDescription"))->setText(QString::fromLatin1(r.description));
        d->findChild<QLineEdit *>(QStringLiteral("entryTransfer"))->setText(QString::fromLatin1(r.transfer));
        // Negative amounts are refused: the type decides the direction.
        const auto before = db.bankEntries(card).size();
        amount->setText(QStringLiteral("-1.00"));
        d->findChild<QPushButton *>(QStringLiteral("saveButton"))->click();
        if (db.bankEntries(card).size() != before)
          failure = QStringLiteral("negative card amount was saved");
        amount->setText(QString::fromLatin1(r.amount));
        d->findChild<QPushButton *>(QStringLiteral("saveButton"))->click();
        if (db.bankEntries(card).size() != before + 1)
          failure = QStringLiteral("card entry was not saved");
        d->reject();
      });
      w.newEntry();
      QVERIFY2(failure.isEmpty(), qPrintable(failure));
    }

    BankEntry pay;
    pay.accountId = bank;
    pay.date = QDate(2027, 1, 5);
    pay.description = QStringLiteral("Payment to Example Card");
    pay.amount = -50000;
    pay.transferId = 1;
    QVERIFY(db.addBankEntry(pay));

    auto entries = db.bankEntries(card);
    QCOMPARE(entries.size(), 4);
    QCOMPARE(entries.at(0).amount, 24510);
    QCOMPARE(entries.at(1).amount, -50000);
    QCOMPARE(entries.at(2).amount, -2054);
    QCOMPARE(entries.at(3).amount, 1000);
    QCOMPARE(entries.at(3).type, QStringLiteral("fee"));
    QVERIFY(db.setBankEntryFlags(entries.at(0).id, true, true));
    QVERIFY(db.setBankEntryCleared(entries.at(1).id, true));

    w.refresh();
    w.showAccount(card);
    scrolltest::settle();
    auto *t = cardtest::table(w);
    QVERIFY(t);
    QStringList headers;
    for (int c = 0; c < t->columnCount(); ++c)
      headers << t->horizontalHeaderItem(c)->text();
    QCOMPARE(headers, (QStringList{QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Payee/Description"),
                                   QStringLiteral("Charge"), QStringLiteral("Payment/Credit"), QStringLiteral("C"),
                                   QStringLiteral("Notes"), QStringLiteral("Balance Owed")}));
    QCOMPARE(t->rowCount(), 5);
    QCOMPARE(t->item(0, 1)->text(), QStringLiteral("Opening balance owed, 2026-12-31"));
    QCOMPARE(t->item(0, 7)->text(), QStringLiteral("Owed $1,000.00"));
    QCOMPARE(t->item(1, 1)->text(), QStringLiteral("Charge"));
    QCOMPARE(t->item(1, 3)->text(), QStringLiteral("$245.10"));
    QVERIFY(t->item(1, 4)->text().isEmpty());
    QCOMPARE(t->item(1, 5)->text(), QStringLiteral("R"));
    QCOMPARE(t->item(2, 4)->text(), QStringLiteral("$500.00"));
    QVERIFY(t->item(2, 3)->text().isEmpty());
    QCOMPARE(t->item(2, 5)->text(), QStringLiteral("c"));
    QVERIFY(t->item(2, 6)->text().contains(QStringLiteral("[transfer 1]")));
    QCOMPARE(t->item(3, 4)->text(), QStringLiteral("$20.54"));
    QCOMPARE(t->item(4, 1)->text(), QStringLiteral("Fee/Interest"));
    QCOMPARE(t->item(4, 3)->text(), QStringLiteral("$10.00"));
    QCOMPARE(t->item(4, 7)->text(), QStringLiteral("Owed $734.56"));
    const QString header = w.pages()->currentWidget()->findChild<QLabel *>(QStringLiteral("accountHeader"))->text();
    QVERIFY2(header.contains(QStringLiteral("Credit Card account")), qPrintable(header));
    QVERIFY2(header.contains(QStringLiteral("Opening balance owed: $1,000.00")), qPrintable(header));
    t->clearSelection();
    cardtest::shoot(&w, QStringLiteral("credit-card-register.png"), failure);

    w.showSummary();
    scrolltest::settle();
    auto *summary = w.summaryTable();
    QCOMPARE(summary->rowCount(), 4);
    QCOMPARE(summary->item(0, 2)->text(), QStringLiteral("$2,000.00"));
    QCOMPARE(summary->item(1, 1)->text(), QStringLiteral("Credit Card"));
    QCOMPARE(summary->item(1, 2)->text(), QStringLiteral("Owed $734.56"));
    QCOMPARE(summary->item(2, 0)->text(), QStringLiteral("Assets (bank and brokerage)"));
    QCOMPARE(summary->item(2, 2)->text(), QStringLiteral("$2,000.00"));
    QCOMPARE(summary->item(3, 0)->text(), QStringLiteral("Liabilities (credit cards)"));
    QCOMPARE(summary->item(3, 2)->text(), QStringLiteral("Owed $734.56"));
    QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Net worth = $1,265.44"));
    cardtest::shoot(&w, QStringLiteral("summary-liabilities.png"), failure);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));

    // Right-click menu: Edit, Duplicate, History, Delete.
    w.showAccount(card);
    scrolltest::settle();
    const qint64 refund = entries.at(2).id;
    QString menuItems;
    auto context = [&](qint64 entryId, const QString &action, const std::function<void(QWidget *)> &handle) {
      auto *table = cardtest::table(w);
      int row = -1;
      for (int r = 0; r < table->rowCount(); ++r)
        if (table->item(r, 0)->data(Qt::UserRole + 10).toLongLong() == entryId)
          row = r;
      if (row < 0) {
        failure = QStringLiteral("entry row not found");
        return;
      }
      QTimer::singleShot(0, &w, [&, action, handle] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) {
          failure = QStringLiteral("context menu did not open");
          return;
        }
        QStringList items;
        for (QAction *a : menu->actions())
          if (!a->isSeparator())
            items << a->text();
        menuItems = items.join(QLatin1Char('|'));
        auto *chosen = menu->findChild<QAction *>(action);
        if (!chosen) {
          failure = QStringLiteral("context menu action missing: ") + action;
          menu->close();
          return;
        }
        QTimer::singleShot(0, &w, [&, handle] {
          QWidget *d = QApplication::activeModalWidget();
          if (!d) {
            failure = QStringLiteral("dialog did not open after context menu");
            return;
          }
          handle(d);
        });
        chosen->trigger();
      });
      table->scrollToItem(table->item(row, 2));
      registertest::sendRightClick(table, table->visualItemRect(table->item(row, 2)).center());
      QTest::qWait(30);
    };

    context(refund, QStringLiteral("registerEditEntry"), [&](QWidget *d) {
      auto *amount = d->findChild<QLineEdit *>(QStringLiteral("entryAmount"));
      if (!amount) {
        failure = QStringLiteral("edit dialog did not open");
      } else {
        if (amount->text() != QLatin1String("20.54"))
          failure = QStringLiteral("edit amount is ") + amount->text();
        auto *kind = d->findChild<QComboBox *>(QStringLiteral("entryKind"));
        if (kind->currentText() != QLatin1String("Refund"))
          failure = QStringLiteral("edit kind is ") + kind->currentText();
        amount->setText(QStringLiteral("25.54"));
        d->findChild<QPushButton *>(QStringLiteral("saveButton"))->click();
      }
      if (d->isVisible())
        static_cast<QDialog *>(d)->reject();
    });
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(menuItems, QStringLiteral("Edit Entry…|Delete Entry…|Duplicate Entry|History…"));
    QCOMPARE(db.bankEntry(refund)->amount, -2554);

    QString history;
    context(refund, QStringLiteral("registerHistory"), [&](QWidget *d) {
      history = cardtest::tableText(d->findChild<QTableWidget *>(QStringLiteral("entryHistory")));
      static_cast<QDialog *>(d)->reject();
    });
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(history, QStringLiteral("Amount: $20.54 → $25.54"));

    QString duplicateKind, duplicateAmount, duplicateTransfer;
    context(entries.at(1).id, QStringLiteral("registerDuplicateEntry"), [&](QWidget *d) {
      if (auto *kind = d->findChild<QComboBox *>(QStringLiteral("entryKind"))) {
        duplicateKind = kind->currentText();
        duplicateAmount = d->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->text();
        duplicateTransfer = d->findChild<QLineEdit *>(QStringLiteral("entryTransfer"))->text();
      }
      static_cast<QDialog *>(d)->reject();
    });
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(duplicateKind, QStringLiteral("Payment"));
    QCOMPARE(duplicateAmount, QStringLiteral("500.00"));
    QVERIFY(duplicateTransfer.isEmpty());
    QCOMPARE(db.bankEntries(card).size(), 4);

    context(refund, QStringLiteral("registerDeleteEntry"), [&](QWidget *d) {
      auto *box = qobject_cast<QMessageBox *>(d);
      if (box && box->button(QMessageBox::Yes))
        box->button(QMessageBox::Yes)->click();
      else
        static_cast<QDialog *>(d)->reject();
    });
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(!db.bankEntry(refund));

    QString deleted;
    QTimer::singleShot(0, &w, [&] {
      auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!d) {
        failure = QStringLiteral("deleted entries did not open");
        return;
      }
      auto *list = d->findChild<QTableWidget *>(QStringLiteral("deletedEntries"));
      if (list && list->rowCount() == 1)
        deleted = list->item(0, 1)->text() + QStringLiteral(" | ") + list->item(0, 2)->text();
      d->reject();
    });
    w.showDeletedEntries();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(deleted, QStringLiteral("Example returned item | Refund $25.54"));

    // Reconcile: the statement balance is the amount owed.
    QTimer::singleShot(0, &w, [&] {
      auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!d || d->objectName() != QLatin1String("reconcileDialog")) {
        failure = QStringLiteral("reconcile dialog did not open");
        if (d)
          d->reject();
        return;
      }
      if (!cardtest::hasLabel(d, QStringLiteral("Statement balance owed:")))
        failure = QStringLiteral("reconcile dialog does not ask for the balance owed");
      d->findChild<QDateEdit *>(QStringLiteral("reconcileStatementDate"))->setDate(QDate(2027, 1, 31));
      auto *list = d->findChild<QTableWidget *>(QStringLiteral("reconcileEntries"));
      for (int r = 0; r < list->rowCount(); ++r)
        list->item(r, 0)->setCheckState(Qt::Checked);
      // The first charge was marked reconciled by hand, and the rest are paid:
      // 1000 + 245.10 - 500 + 10 = 755.10.
      d->findChild<QLineEdit *>(QStringLiteral("reconcileStatementBalance"))->setText(QStringLiteral("755.10"));
      auto *finish = d->findChild<QPushButton *>(QStringLiteral("reconcileFinish"));
      if (!finish->isEnabled()) {
        failure = QStringLiteral("card reconcile could not finish: ") +
                  d->findChild<QLabel *>(QStringLiteral("reconcileStatus"))->text();
        d->reject();
        return;
      }
      finish->click();
    });
    w.showAccount(card);
    w.reconcileAccount();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(db.lastReconcile(card));
    QCOMPARE(db.lastReconcile(card)->endingBalance, 75510);
    for (const auto &e : db.bankEntries(card))
      QVERIFY(e.reconciled);
    // Reconciling the card does not reconcile the checking side of the payment.
    QVERIFY(!db.bankEntries(bank).first().reconciled);
  }

  void moneyFigureScreenshot() {
    const QString shots = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
    if (shots.isEmpty())
      QSKIP("Set ZLEDGER_SCREENSHOT_DIR to save screenshots.");
    QVERIFY(QDir().mkpath(shots));
    const QString extraFonts = qEnvironmentVariable("ZLEDGER_SCREENSHOT_FONTS");
    QList<int> loadedFonts;
    for (const QString &file : extraFonts.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
      const int id = QFontDatabase::addApplicationFont(file);
      QVERIFY2(id >= 0, qPrintable(file));
      loadedFonts << id;
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    {
      Database db;
      const QString path = dir.filePath(QStringLiteral("synthetic.zledger"));
      const QString password = QStringLiteral("test-password-for-example.com");
      QVERIFY(db.createEncrypted(path, password));
      const QDate opening(2026, 12, 1);
      // 3,000,000.00 + 1,114,114.11 checking, savings, deposit 114... 
      // Final net worth: $4,229,104.19.
      const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 111411411, 0, opening});
      db.addAccount({0, QStringLiteral("Sample Savings"), AccountType::Bank, 300000000, 1, opening});
      db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 144114, 2, opening});
      const struct { int day; const char *description; qint64 amount; } entries[] = {
          {2, "Example deposit", 14141414},
          {3, "Example rent", -141414},
          {4, "Contact billing@example.com", -11441},
      };
      qint64 sum = 111411411 + 300000000 - 144114;
      for (const auto &row : entries) {
        BankEntry e;
        e.accountId = bank;
        e.date = QDate(2026, 12, row.day);
        e.description = QString::fromLatin1(row.description);
        e.amount = row.amount;
        QVERIFY(db.addBankEntry(e));
        sum += row.amount;
      }
      BankEntry last;
      last.accountId = bank;
      last.date = QDate(2026, 12, 5);
      last.description = QStringLiteral("Example adjustment");
      last.amount = 422910419 - sum;
      QVERIFY(db.addBankEntry(last));

      theme::loadFontSize();
      theme::apply(*qApp);
      FakeQuoteProvider fake;
      QuoteService quotes(db, fake);
      MainWindow w(db, quotes);
      w.resize(1400, 850);
      w.show();
      QVERIFY(QTest::qWaitForWindowExposed(&w));
      w.refresh();
      w.showSummary();
      scrolltest::settle();
      QCOMPARE(w.summaryTotal()->text(), QStringLiteral("Net worth = $4,229,104.19"));
      QVERIFY(w.grab().save(shots + QStringLiteral("/summary.png")));
      qInfo().noquote() << "Qt" << qVersion() << "theme font" << QFontInfo(theme::font()).family()
                        << "total font" << QFontInfo(w.summaryTotal()->font()).family()
                        << w.summaryTotal()->font().pointSizeF() << w.summaryTotal()->font().bold();
      w.showAccount(bank);
      scrolltest::settle();
      QVERIFY(w.grab().save(shots + QStringLiteral("/register.png")));
    }
    for (int id : loadedFonts)
      QFontDatabase::removeApplicationFont(id);
  }

  void moneyFontUsesLiningFigures() {
    QList<int> ids;
    for (const char *name : {"EBGaramond12-Regular.ttf", "EBGaramond12-Bold.ttf"}) {
      const QString path = QStringLiteral(ZLEDGER_MONEY_FIXTURES "/") + QLatin1String(name);
      const int id = QFontDatabase::addApplicationFont(path);
      QVERIFY2(id >= 0, qPrintable(path));
      ids << id;
    }

    const bool fallback = theme::moneyFontUsesFallback();
    const QFont current = theme::moneyFont();
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    if (!fallback) {
      QVERIFY(current.isFeatureSet(QFont::Tag("lnum")));
      QVERIFY(current.isFeatureSet(QFont::Tag("tnum")));
      QCOMPARE(current.featureValue(QFont::Tag("lnum")), 1u);
      QCOMPARE(current.featureValue(QFont::Tag("tnum")), 1u);
    }
#else
    QVERIFY(fallback);
#endif

    for (bool bold : {false, true}) {
      QFont base(QStringLiteral("EB Garamond"));
      base.setPixelSize(100);
      base.setBold(bold);
      const QFont money = theme::moneyFont(base);
      QCOMPARE(money.bold(), bold);
      QCOMPARE(money.pixelSize(), base.pixelSize());
      // Newer releases of EB Garamond already use lining figures by default.
      bool originalOldstyle = false;
      QTextLayout original(QStringLiteral("013"), base);
      original.beginLayout();
      original.createLine();
      original.endLayout();
      for (const QGlyphRun &run : original.glyphRuns()) {
        const QRawFont raw = run.rawFont();
        for (quint32 glyph : run.glyphIndexes()) {
          if (-raw.boundingRect(glyph).top() < 50)
            originalOldstyle = true;
        }
      }
      if (originalOldstyle && (fallback || bold))
        QCOMPARE(QFontInfo(money).family(), QStringLiteral("zledger Figures"));
      else
        QCOMPARE(QFontInfo(money).family(), QStringLiteral("EB Garamond"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
      if (!fallback) {
        QVERIFY(money.isFeatureSet(QFont::Tag("lnum")));
        QVERIFY(money.isFeatureSet(QFont::Tag("tnum")));
      }
#endif
      QTextLayout layout(QStringLiteral("0123456789"), money);
      layout.beginLayout();
      layout.createLine();
      layout.endLayout();
      int digits = 0;
      for (const QGlyphRun &run : layout.glyphRuns()) {
        const QRawFont raw = run.rawFont();
        for (quint32 glyph : run.glyphIndexes()) {
          const QRectF box = raw.boundingRect(glyph);
          // Lining figures are close to capital height and sit on the baseline.
          QVERIFY2(-box.top() > 55, qPrintable(QStringLiteral("digit %1 top %2").arg(digits).arg(box.top())));
          QVERIFY2(box.bottom() < 10, qPrintable(QStringLiteral("digit %1 bottom %2").arg(digits).arg(box.bottom())));
          ++digits;
        }
      }
      QCOMPARE(digits, 10);
    }

    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *label = new QLabel(QStringLiteral("Net worth = $4,229,104.19"), &window);
    label->setObjectName(QStringLiteral("summaryTotal"));
    auto *edit = new QLineEdit(QStringLiteral("1114.41"), &window);
    layout->addWidget(label);
    layout->addWidget(edit);
    theme::apply(&window);
    theme::applyMoneyFont(label);
    theme::applyMoneyFont(edit);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.grab();
    const QFont expected = theme::moneyFont();
    QCOMPARE(QFontInfo(edit->font()).family(), QFontInfo(expected).family());
    QFont boldBase = theme::font();
    boldBase.setBold(true);
    QCOMPARE(QFontInfo(label->font()).family(), QFontInfo(theme::moneyFont(boldBase)).family());
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    if (!fallback) {
      QVERIFY(label->font().isFeatureSet(QFont::Tag("lnum")));
      QVERIFY(edit->font().isFeatureSet(QFont::Tag("tnum")));
    }
#endif
    QVERIFY(QFile::exists(QStringLiteral(":/zledger/fonts/OFL.txt")));
    for (int id : ids)
      QFontDatabase::removeApplicationFont(id);
  }

};

QTEST_MAIN(TstUi)
#include "tst_ui.moc"
