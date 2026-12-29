#include "MainWindow.hpp"

#include <QAction>
#include <QDateTime>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimeZone>
#include <QToolBar>
#include <QVBoxLayout>

#include "version.hpp"

namespace zledger {
namespace {

QTableWidgetItem *ro(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
  auto *item = new QTableWidgetItem(text);
  item->setFlags(item->flags() & ~Qt::ItemIsEditable);
  item->setTextAlignment(align);
  return item;
}

QTableWidget *readOnlyTable(const QStringList &headers, QWidget *parent) {
  auto *t = new QTableWidget(0, static_cast<int>(headers.size()), parent);
  t->setHorizontalHeaderLabels(headers);
  t->setEditTriggers(QAbstractItemView::NoEditTriggers);
  t->setSelectionBehavior(QAbstractItemView::SelectRows);
  t->horizontalHeader()->setStretchLastSection(true);
  t->verticalHeader()->setVisible(false);
  return t;
}

} // namespace

MainWindow::MainWindow(Database &db, QuoteService &quotes, QWidget *parent)
    : QMainWindow(parent), m_db(db), m_quotes(quotes) {
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
  resize(1000, 640);

  auto *toolbar = addToolBar(QStringLiteral("Main"));
  toolbar->setMovable(false);
  auto *summaryAction = toolbar->addAction(QStringLiteral("Summary"));
  connect(summaryAction, &QAction::triggered, this, &MainWindow::showSummary);
  auto *refreshAction = toolbar->addAction(QStringLiteral("Refresh Quotes"));
  connect(refreshAction, &QAction::triggered, this, [this] {
    m_quotes.refresh(m_quotes.heldSymbols());
    refresh();
  });
  auto *spacer = new QWidget(this);
  spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  toolbar->addWidget(spacer);
  auto *lockAction = toolbar->addAction(QStringLiteral("Lock"));
  lockAction->setObjectName(QStringLiteral("lockAction"));
  connect(lockAction, &QAction::triggered, this, &MainWindow::lockRequested);

  m_sidebar = new QListWidget(this);
  m_sidebar->setObjectName(QStringLiteral("sidebar"));
  m_pages = new QStackedWidget(this);
  m_pages->setObjectName(QStringLiteral("pages"));

  auto *splitter = new QSplitter(this);
  splitter->addWidget(m_sidebar);
  splitter->addWidget(m_pages);
  splitter->setStretchFactor(1, 1);
  splitter->setSizes({200, 800});
  setCentralWidget(splitter);

  connect(m_sidebar, &QListWidget::currentRowChanged, this, [this](int row) {
    if (row < 0)
      return;
    const qint64 id = m_sidebar->item(row)->data(Qt::UserRole).toLongLong();
    if (id == 0)
      showSummary();
    else
      showAccount(id);
  });
  refresh();
}

QWidget *MainWindow::buildSummaryPage() {
  auto *page = new QWidget(this);
  page->setObjectName(QStringLiteral("summaryPage"));
  auto *layout = new QVBoxLayout(page);
  auto *title = new QLabel(QStringLiteral("<h2>Summary</h2>"), page);
  layout->addWidget(title);
  auto *hint = new QLabel(QStringLiteral("Read-only. Nothing can be edited on this screen."), page);
  hint->setObjectName(QStringLiteral("summaryHint"));
  layout->addWidget(hint);

  m_summaryTable = readOnlyTable({QStringLiteral("Account"), QStringLiteral("Type"), QStringLiteral("Value"),
                                  QStringLiteral("Quotes")},
                                 page);
  m_summaryTable->setObjectName(QStringLiteral("summaryTable"));
  layout->addWidget(m_summaryTable);

  m_total = new QLabel(page);
  m_total->setObjectName(QStringLiteral("summaryTotal"));
  QFont f = m_total->font();
  f.setBold(true);
  f.setPointSizeF(f.pointSizeF() * 1.2);
  m_total->setFont(f);
  layout->addWidget(m_total);

  m_quoteStatus = new QLabel(page);
  m_quoteStatus->setObjectName(QStringLiteral("quoteStatus"));
  layout->addWidget(m_quoteStatus);
  return page;
}

QWidget *MainWindow::buildAccountPage(const Account &a) {
  const bool bank = a.type == AccountType::Bank;
  auto *page = new QWidget(this);
  page->setObjectName(bank ? QStringLiteral("bankPage") : QStringLiteral("brokeragePage"));
  page->setAutoFillBackground(true);
  page->setStyleSheet(QStringLiteral("QWidget#%1 { background-color: %2; }")
                          .arg(page->objectName(), QLatin1String(bank ? kBankColor : kBrokerageColor)));
  auto *layout = new QVBoxLayout(page);
  auto *header = new QLabel(QStringLiteral("<h2>%1</h2><p>%2 account &nbsp; Starting balance: %3</p>")
                                .arg(a.name.toHtmlEscaped(), bank ? QStringLiteral("Bank") : QStringLiteral("Brokerage"),
                                     formatCents(a.startingBalance)),
                            page);
  layout->addWidget(header);

  if (bank) {
    auto *t = readOnlyTable({QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Number"),
                             QStringLiteral("Description"), QStringLiteral("Amount"),
                             QStringLiteral("Cleared / Reconciled"), QStringLiteral("Notes"),
                             QStringLiteral("Balance")},
                            page);
    const auto entries = m_db.bankEntries(a.id);
    const auto running = runningBalances(a, entries);
    for (int i = 0; i < entries.size(); ++i) {
      const auto &e = entries.at(i);
      t->insertRow(i);
      t->setItem(i, 0, ro(e.date.toString(Qt::ISODate)));
      t->setItem(i, 1, ro(e.type));
      t->setItem(i, 2, ro(e.number));
      t->setItem(i, 3, ro(e.description));
      t->setItem(i, 4, ro(formatCents(e.amount), Qt::AlignRight | Qt::AlignVCenter));
      t->setItem(i, 5, ro(e.reconciled ? QStringLiteral("Reconciled")
                                       : (e.cleared ? QStringLiteral("Cleared") : QString())));
      t->setItem(i, 6, ro(e.notes));
      t->setItem(i, 7, ro(formatCents(running.at(i)), Qt::AlignRight | Qt::AlignVCenter));
    }
    layout->addWidget(t);
  } else {
    auto *t = readOnlyTable({QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Description"),
                             QStringLiteral("Symbol"), QStringLiteral("Shares"), QStringLiteral("Cost Basis"),
                             QStringLiteral("Notes")},
                            page);
    const auto entries = m_db.brokerageEntries(a.id);
    for (int i = 0; i < entries.size(); ++i) {
      const auto &e = entries.at(i);
      t->insertRow(i);
      t->setItem(i, 0, ro(e.date.toString(Qt::ISODate)));
      t->setItem(i, 1, ro(e.type));
      t->setItem(i, 2, ro(e.description));
      t->setItem(i, 3, ro(e.symbol));
      t->setItem(i, 4, ro(formatSharesE6(e.shares), Qt::AlignRight | Qt::AlignVCenter));
      t->setItem(i, 5, ro(formatCents(e.costBasis), Qt::AlignRight | Qt::AlignVCenter));
      t->setItem(i, 6, ro(e.notes));
    }
    layout->addWidget(t);
  }
  auto *note = new QLabel(QStringLiteral("Editing entries arrives in a later version."), page);
  layout->addWidget(note);
  return page;
}

void MainWindow::refresh() {
  const qint64 previous = m_sidebar->currentItem() ? m_sidebar->currentItem()->data(Qt::UserRole).toLongLong() : 0;
  while (m_pages->count() > 0) {
    QWidget *w = m_pages->widget(0);
    m_pages->removeWidget(w);
    w->deleteLater();
  }
  m_sidebar->blockSignals(true);
  m_sidebar->clear();

  m_pages->addWidget(buildSummaryPage());
  auto *summaryItem = new QListWidgetItem(QStringLiteral("Summary"), m_sidebar);
  summaryItem->setData(Qt::UserRole, 0);

  const QDateTime now = QDateTime::currentDateTimeUtc();
  Valuator valuator(m_db, m_quotes);
  const Summary s = valuator.summary(now);
  int row = 0;
  for (const AccountValue &v : s.accounts) {
    const bool bank = v.account.type == AccountType::Bank;
    m_summaryTable->insertRow(row);
    m_summaryTable->setItem(row, 0, ro(v.account.name));
    m_summaryTable->setItem(row, 1, ro(bank ? QStringLiteral("Bank") : QStringLiteral("Brokerage")));
    m_summaryTable->setItem(row, 2, ro(formatCents(v.value), Qt::AlignRight | Qt::AlignVCenter));
    QString status;
    if (v.incomplete)
      status = QStringLiteral("price missing");
    else if (v.stale)
      status = v.oldestPriceAsOf.isValid()
                   ? QStringLiteral("stale as of %1").arg(v.oldestPriceAsOf.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")))
                   : QStringLiteral("stale");
    m_summaryTable->setItem(row, 3, ro(status));
    for (int c = 0; c < m_summaryTable->columnCount(); ++c)
      m_summaryTable->item(row, c)->setBackground(QColor(QLatin1String(bank ? kBankColor : kBrokerageColor)));
    ++row;

    QWidget *page = buildAccountPage(v.account);
    m_pages->addWidget(page);
    auto *item = new QListWidgetItem(v.account.name, m_sidebar);
    item->setData(Qt::UserRole, v.account.id);
    item->setBackground(QColor(QLatin1String(bank ? kBankColor : kBrokerageColor)));
  }
  m_sidebar->blockSignals(false);

  QString total = QStringLiteral("Total = %1").arg(formatCents(s.total));
  if (s.incomplete)
    total += QStringLiteral("  (incomplete: a holding has no known price)");
  m_total->setText(total);
  m_quoteStatus->setText(s.stale ? QStringLiteral("Some brokerage prices are stale (last known price carried forward).")
                                 : QString());

  // Restore selection.
  int select = 0;
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == previous)
      select = i;
  }
  m_sidebar->setCurrentRow(select);
}

void MainWindow::showSummary() {
  m_pages->setCurrentIndex(0);
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
}

void MainWindow::showAccount(qint64 accountId) {
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == accountId) {
      m_pages->setCurrentIndex(i); // page 0 is the summary; sidebar row i maps to page i
      setWindowTitle(QStringLiteral("zledger %1 — %2")
                         .arg(QLatin1String(kVersionString), m_sidebar->item(i)->text()));
      return;
    }
  }
}

} // namespace zledger
