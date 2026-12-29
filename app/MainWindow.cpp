#include "MainWindow.hpp"

#include <QAction>
#include <QDateTime>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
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

QTableWidgetItem *money(Cents amount) {
  auto *item = ro(formatCents(amount), Qt::AlignRight | Qt::AlignVCenter);
  item->setData(theme::kAmountRole, amount);
  item->setForeground(theme::ink(amount));
  return item;
}

QTableWidget *readOnlyTable(const QStringList &headers, QWidget *parent) {
  auto *t = theme::createTable(headers, parent);
  t->setEditTriggers(QAbstractItemView::NoEditTriggers);
  t->setSelectionBehavior(QAbstractItemView::SelectRows);
  t->horizontalHeader()->setStretchLastSection(true);
  t->verticalHeader()->setVisible(false);
  return t;
}

} // namespace

MainWindow::MainWindow(Database &db, QuoteService &quotes, QWidget *parent)
    : QMainWindow(parent), m_db(db), m_quotes(quotes) {
  theme::apply(this);
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
  resize(1180, 680);

  auto *toolbar = addToolBar(QStringLiteral("Main"));
  toolbar->setMovable(false);
  auto *summaryAction = toolbar->addAction(QStringLiteral("Summary"));
  connect(summaryAction, &QAction::triggered, this, &MainWindow::showSummary);
  auto *refreshAction = toolbar->addAction(QStringLiteral("Refresh Quotes"));
  connect(refreshAction, &QAction::triggered, this, [this] {
    m_quotes.refresh(m_quotes.heldSymbols());
    if (m_db.isEncrypted() && !m_db.save(false))
      QMessageBox::warning(this, QStringLiteral("zledger"), m_db.lastError());
    refresh();
  });
  m_moveUp = toolbar->addAction(QStringLiteral("Move Up"));
  m_moveUp->setObjectName(QStringLiteral("moveUpAction"));
  m_moveDown = toolbar->addAction(QStringLiteral("Move Down"));
  m_moveDown->setObjectName(QStringLiteral("moveDownAction"));
  connect(m_moveUp, &QAction::triggered, this, [this] { moveSelected(-1); });
  connect(m_moveDown, &QAction::triggered, this, [this] { moveSelected(1); });
  auto *spacer = new QWidget(this);
  spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  toolbar->addWidget(spacer);
  auto *lockAction = toolbar->addAction(QStringLiteral("Lock"));
  lockAction->setObjectName(QStringLiteral("lockAction"));
  connect(lockAction, &QAction::triggered, this, &MainWindow::lockRequested);

  m_sidebar = new QListWidget(this);
  m_sidebar->setObjectName(QStringLiteral("sidebar"));
  theme::styleSidebar(m_sidebar);
  m_pages = new QStackedWidget(this);
  m_pages->setObjectName(QStringLiteral("pages"));

  auto *splitter = new QSplitter(this);
  splitter->addWidget(m_sidebar);
  splitter->addWidget(m_pages);
  splitter->setStretchFactor(1, 1);
  splitter->setSizes({180, 1000});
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
  layout->setContentsMargins(18, 14, 18, 14);
  auto *title = new QLabel(QStringLiteral("<h2>Summary</h2>"), page);
  layout->addWidget(title);
  auto *hint = new QLabel(QStringLiteral("Read-only. Nothing can be edited on this screen."), page);
  hint->setObjectName(QStringLiteral("summaryHint"));
  layout->addWidget(hint);

  m_summaryTable = readOnlyTable({QStringLiteral("Account"), QStringLiteral("Type"), QStringLiteral("Value"),
                                  QStringLiteral("Quotes")},
                                 page);
  m_summaryTable->setObjectName(QStringLiteral("summaryTable"));
  m_summaryTable->setSelectionMode(QAbstractItemView::SingleSelection);
  connect(m_summaryTable, &QTableWidget::currentCellChanged, this,
          [this](int, int, int, int) {
            if (m_pages->currentWidget() && m_pages->currentWidget()->objectName() == QLatin1String("summaryPage"))
              updateMoveActions();
          });
  layout->addWidget(m_summaryTable);

  m_total = new QLabel(page);
  m_total->setObjectName(QStringLiteral("summaryTotal"));
  QFont f = m_total->font();
  f.setBold(true);
  f.setPointSizeF(f.pointSizeF() * 1.2);
  m_total->setFont(f);
  m_total->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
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
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(18, 14, 18, 14);
  auto *header = new QLabel(QStringLiteral("<h2>%1</h2><p>%2 account &nbsp; Starting balance: %3</p>")
                                .arg(a.name.toHtmlEscaped(), bank ? QStringLiteral("Bank") : QStringLiteral("Brokerage"),
                                     theme::amountHtml(a.startingBalance)),
                            page);
  header->setObjectName(QStringLiteral("accountHeader"));
  header->setProperty("accountType", accountTypeName(a.type));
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
      t->setItem(i, 4, money(e.amount));
      t->setItem(i, 5, ro(e.reconciled ? QStringLiteral("Reconciled")
                                       : (e.cleared ? QStringLiteral("Cleared") : QString())));
      t->setItem(i, 6, ro(e.notes));
      t->setItem(i, 7, money(running.at(i)));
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
      t->setItem(i, 5, money(e.costBasis));
      t->setItem(i, 6, ro(e.notes));
    }
    layout->addWidget(t);
  }
  auto *note = new QLabel(QStringLiteral("Editing entries arrives in a later version."), page);
  note->setObjectName(QStringLiteral("accountNote"));
  layout->addWidget(note);
  for (auto *table : page->findChildren<QTableWidget *>()) {
    const QList<int> widths = bank ? QList<int>{112, 88, 82, 160, 108, 185, 70, 108}
                                   : QList<int>{116, 90, 220, 100, 100, 120, 110};
    for (int c = 0; c < widths.size(); ++c)
      table->setColumnWidth(c, widths.at(c));
    table->horizontalHeader()->setStretchLastSection(false);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
  }
  return page;
}

void MainWindow::refresh() {
  const qint64 previous = m_sidebar->currentItem() ? m_sidebar->currentItem()->data(Qt::UserRole).toLongLong() : 0;
  while (m_pages->count() > 0) {
    QWidget *w = m_pages->widget(0);
    m_pages->removeWidget(w);
    w->hide();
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
    m_summaryTable->setItem(row, 2, money(v.value));
    QString status;
    if (v.incomplete)
      status = QStringLiteral("price missing");
    else if (v.stale)
      status = v.oldestPriceAsOf.isValid()
                   ? QStringLiteral("stale as of %1").arg(v.oldestPriceAsOf.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")))
                   : QStringLiteral("stale");
    m_summaryTable->setItem(row, 3, ro(status));
    m_summaryTable->item(row, 0)->setData(theme::kAccentRole, theme::accountAccent(bank));
    m_summaryTable->item(row, 1)->setBackground(QColor(QLatin1String(bank ? kBankColor : kBrokerageColor)));
    ++row;

    QWidget *page = buildAccountPage(v.account);
    m_pages->addWidget(page);
    auto *item = new QListWidgetItem(v.account.name, m_sidebar);
    item->setData(Qt::UserRole, v.account.id);
    item->setData(theme::kAccentRole, theme::accountAccent(bank));
  }
  m_sidebar->blockSignals(false);
  m_summaryTable->setColumnWidth(0, 240);
  m_summaryTable->setColumnWidth(1, 130);
  m_summaryTable->setColumnWidth(2, 180);

  QString total = QStringLiteral("Total = %1").arg(formatCents(s.total));
  if (s.incomplete)
    total += QStringLiteral("  (incomplete: a holding has no known price)");
  m_total->setText(total);
  theme::markNegative(m_total, s.total);
  m_quoteStatus->setText(s.stale ? QStringLiteral("Some brokerage prices are stale (last known price carried forward).")
                                 : QString());

  // Restore selection.
  int select = 0;
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == previous)
      select = i;
  }
  m_sidebar->setCurrentRow(select);
  updateMoveActions();
}

void MainWindow::moveSelected(int direction) {
  const qint64 id = selectedAccount();
  if (id == 0 || !m_db.moveAccount(id, direction))
    return;
  const bool fromSummary = m_pages->currentIndex() == 0;
  refresh();
  for (int i = 1; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() != id)
      continue;
    if (fromSummary) {
      m_sidebar->setCurrentRow(0);
      m_summaryTable->selectRow(i - 1);
      m_summaryTable->setCurrentCell(i - 1, 0);
      showSummary();
    } else {
      m_sidebar->setCurrentRow(i);
      showAccount(id);
    }
    break;
  }
  updateMoveActions();
}

qint64 MainWindow::selectedAccount() const {
  const int current = m_pages->currentIndex();
  if (current > 0 && m_sidebar->item(current))
    return m_sidebar->item(current)->data(Qt::UserRole).toLongLong();
  const int row = m_summaryTable->currentRow();
  if (row >= 0 && m_sidebar->item(row + 1))
    return m_sidebar->item(row + 1)->data(Qt::UserRole).toLongLong();
  return 0;
}

void MainWindow::updateMoveActions() {
  const qint64 id = selectedAccount();
  int index = -1;
  for (int i = 1; i < m_sidebar->count(); ++i)
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == id)
      index = i;
  m_moveUp->setEnabled(index > 1);
  m_moveDown->setEnabled(index > 0 && index < m_sidebar->count() - 1);
}

void MainWindow::showSummary() {
  m_pages->setCurrentIndex(0);
  updateMoveActions();
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
}

void MainWindow::showAccount(qint64 accountId) {
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == accountId) {
      m_pages->setCurrentIndex(i); // page 0 is the summary; sidebar row i maps to page i
      updateMoveActions();
      setWindowTitle(QStringLiteral("zledger %1 — %2")
                         .arg(QLatin1String(kVersionString), m_sidebar->item(i)->text()));
      return;
    }
  }
}

} // namespace zledger
