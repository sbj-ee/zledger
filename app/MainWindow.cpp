#include <QInputDialog>
#include "MainWindow.hpp"
#include "ServerMode.hpp"

#include "Auth.hpp"
#include "Backup.hpp"
#include "BackupDialogs.hpp"
#include "ReconcileDialogs.hpp"

#include "Editors.hpp"
#include "HistoryDialogs.hpp"
#include "EntryRules.hpp"
#include "QuoteFreshness.hpp"
#include "Updater.hpp"

#include <QCoreApplication>
#include <QAction>
#include <QActionGroup>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QLineEdit>
#include <QPainter>
#include <QStyleOptionFrame>
#include <functional>
#include <memory>
#include <QHeaderView>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QFileInfo>
#include <QPointer>
#include <QPushButton>
#include <QItemSelectionModel>
#include <QScrollBar>
#include <QShowEvent>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QTimeZone>
#include <QToolBar>
#include <QVBoxLayout>

#include "version.hpp"

namespace zledger {
namespace {

class BackupFolderEdit : public QLineEdit {
public:
  explicit BackupFolderEdit(QWidget *parent) : QLineEdit(parent) {
    connect(this, &QLineEdit::textChanged, this, [this](const QString &value) { setToolTip(value); });
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    QStyleOptionFrame panel;
    initStyleOption(&panel);
    const QRect contents = style()->subElementRect(QStyle::SE_LineEditContents, &panel, this);
    const QRect area = contents.adjusted(3, 0, -3, 0);
    if (hasFocus() || fontMetrics().horizontalAdvance(text()) <= area.width()) {
      QLineEdit::paintEvent(event);
      return;
    }
    // remains the full path.
    // Keep the themed frame and background of the normal line edit.
    QLineEdit::paintEvent(event);
    QPainter painter(this);
    painter.fillRect(contents, QColor("#fbf6e8"));
    painter.setPen(theme::palette().color(QPalette::Text));
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), Qt::ElideMiddle, area.width()));
  }
};

constexpr int kEntryIdRole = Qt::UserRole + 10;
constexpr int kAccountIdRole = Qt::UserRole + 11;
// Bank register marker column: blank = not cleared, "c" = cleared,
// "R" = reconciled. Cleared ticks are made in the reconcile dialog.
constexpr int kMarkerColumn = 5;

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

// Credit card balances are amounts owed, shown as "Owed $1,234.56".
QTableWidgetItem *owed(Cents amount) {
  auto *item = ro(formatOwed(amount), Qt::AlignRight | Qt::AlignVCenter);
  item->setData(theme::kAmountRole, amount);
  return item;
}

QTableWidgetItem *markerItem(const BankEntry &e) {
  auto *item = ro(e.reconciled ? QStringLiteral("R") : e.cleared ? QStringLiteral("c") : QString(),
                  Qt::AlignCenter);
  // Qt items are user-checkable by default; the marker is display only.
  item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
  item->setToolTip(e.reconciled ? QStringLiteral("R: reconciled")
                               : e.cleared ? QStringLiteral("c: cleared, not yet reconciled")
                                           : QStringLiteral("Not cleared"));
  return item;
}

QTableWidget *readOnlyTable(const QStringList &headers, QWidget *parent) {
  auto *t = theme::createTable(headers, parent);
  t->setEditTriggers(QAbstractItemView::NoEditTriggers);
  t->setSelectionBehavior(QAbstractItemView::SelectRows);
  t->setSelectionMode(QAbstractItemView::SingleSelection);
  t->horizontalHeader()->setStretchLastSection(true);
  t->verticalHeader()->setVisible(false);
  return t;
}

const char *const kBeforeOpening = "before opening date, not in balance";

// Adds the fixed opening row and marks entries dated before it. Entries are
// ordered by date, so earlier entries appear above the opening row.
void addOpeningRow(QTableWidget *t, const Account &a, const QVector<QDate> &dates) {
  const bool card = isCreditCard(a.type);
  const bool bank = a.type == AccountType::Bank || card;
  const QString before = QString::fromLatin1(kBeforeOpening);
  int openingRow = -1;
  for (int i = 0; i < dates.size(); ++i) {
    if (beforeOpening(a, dates.at(i))) {
      const int descriptionColumn = bank ? 3 : 2;
      auto *description = t->item(i, descriptionColumn);
      // Keep the original description; the delegate draws a short marker before it.
      description->setData(theme::kPreOpeningMarkerRole, true);
      const int preBalance = card ? 7 : bank ? 8 : 10;
      delete t->takeItem(i, preBalance);
      t->setItem(i, preBalance, ro(QStringLiteral("—"), Qt::AlignRight | Qt::AlignVCenter));
      const QString tip = QStringLiteral("Dated before the opening balance on %1: %2. "
                                         "The opening balance already includes this entry.")
                              .arg(a.openingDate.toString(Qt::ISODate), before);
      const QString originalDescription = description->text();
      description->setData(Qt::AccessibleTextRole,
                           theme::preOpeningMarker() + QStringLiteral(": ") + before +
                               (originalDescription.isEmpty() ? QString() : QStringLiteral(" — ") + originalDescription));
      for (int c = 0; c < t->columnCount(); ++c) {
        if (auto *item = t->item(i, c)) {
          item->setData(theme::kPreOpeningRole, true);
          item->setToolTip(item->toolTip().isEmpty() ? tip : item->toolTip() + QLatin1Char('\n') + tip);
        }
      }
    } else if (openingRow < 0) {
      openingRow = i;
    }
  }
  if (openingRow < 0)
    openingRow = static_cast<int>(dates.size());
  t->insertRow(openingRow);
  for (int c = 0; c < t->columnCount(); ++c) {
    auto *item = ro(QString());
    t->setItem(openingRow, c, item);
  }
  const QString date = a.openingDate.isValid() ? a.openingDate.toString(Qt::ISODate) : QString();
  const QString text = date.isEmpty() ? QStringLiteral("Opening balance")
                                      : QStringLiteral("Opening balance, %1").arg(date);
  t->item(openingRow, 0)->setText(date);
  // Span the columns before the amount so the full opening label is visible
  // without widening the register.
  const int span = card ? 2 : bank ? 3 : 4;
  if (card && !date.isEmpty())
    t->item(openingRow, 1)->setText(QStringLiteral("Opening balance owed, %1").arg(date));
  else if (card)
    t->item(openingRow, 1)->setText(QStringLiteral("Opening balance owed"));
  else
    t->item(openingRow, 1)->setText(text);
  t->setSpan(openingRow, 1, 1, span);
  if (!card) {
    const int amountColumn = bank ? 4 : 8;
    delete t->takeItem(openingRow, amountColumn);
    t->setItem(openingRow, amountColumn, money(a.startingBalance));
  }
  const int balanceColumn = card ? 7 : bank ? 8 : 10;
  delete t->takeItem(openingRow, balanceColumn);
  t->setItem(openingRow, balanceColumn, card ? owed(a.startingBalance) : money(a.startingBalance));
  for (int c = 0; c < t->columnCount(); ++c) {
    auto *item = t->item(openingRow, c);
    QFont f = theme::font();
    f.setBold(true);
    item->setFont(f);
    item->setData(theme::kOpeningRole, true);
    item->setToolTip(card ? QStringLiteral("Opening balance owed. Running balances owed start from this amount.")
                     : a.type == AccountType::Bank
                         ? QStringLiteral("Opening balance. Running balances start from this amount.")
                         : QStringLiteral("Opening cash balance. Cash and holdings are calculated from this date onward."));
  }
  t->setProperty("openingRow", openingRow);
}

int registerRow(QTableWidget *t, qint64 entryId) {
  for (int row = 0; row < t->rowCount(); ++row) {
    const auto *item = t->item(row, 0);
    if (item && entryId != 0 && item->data(kEntryIdRole).toLongLong() == entryId)
      return row;
  }
  return -1;
}

void selectRegisterRow(QTableWidget *t, int row, int column = 0, bool selected = true) {
  if (row < 0 || row >= t->rowCount()) {
    t->selectionModel()->clear();
    return;
  }
  const QModelIndex index = t->model()->index(row, qBound(0, column, t->columnCount() - 1));
  t->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
  if (selected)
    t->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  else
    t->selectionModel()->clearSelection();
}

// Change only the vertical position; the horizontal position is handled separately.
void scrollRegisterTo(QTableWidget *t, int row, QAbstractItemView::ScrollHint hint) {
  const int horizontal = t->horizontalScrollBar()->value();
  t->scrollTo(t->model()->index(row, 0), hint);
  t->horizontalScrollBar()->setValue(horizontal);
}

void showRegisterBalance(QTableWidget *t, int row) {
  const int vertical = t->verticalScrollBar()->value();
  const QModelIndex balance = t->model()->index(row, t->columnCount() - 1);
  const QRect rect = t->visualRect(balance);
  if (rect.isEmpty() || rect.left() < 0 || rect.right() >= t->viewport()->width())
    t->scrollTo(balance, QAbstractItemView::EnsureVisible);
  t->verticalScrollBar()->setValue(vertical);
}

QVector<Cents> brokerageRunningCash(const Account &a, const QVector<BrokerageEntry> &entries) {
  QVector<Cents> out;
  Cents cash = a.startingBalance;
  for (const auto &e : entries) {
    if (beforeOpening(a, e.date)) {
      out.append(cash);
      continue;
    }
    if (e.cashAmount) {
      cash += *e.cashAmount;
    } else if (e.type == QLatin1String("buy") || e.type == QLatin1String("fee")) {
      cash -= e.costBasis + e.fees;
    } else if (e.type == QLatin1String("sell")) {
      cash += e.costBasis - e.fees;
    } else if (e.type == QLatin1String("div") || e.type == QLatin1String("interest")) {
      cash += e.costBasis;
    }
    out.append(cash);
  }
  return out;
}

class QuoteFetchThread : public QThread {
public:
  QuoteFetchThread(QuoteProvider &provider, QString symbol, QObject *parent)
      : QThread(parent), m_provider(provider), m_symbol(std::move(symbol)) {}

  std::optional<Quote> quote;
  QString error;
  QString symbol() const { return m_symbol; }

protected:
  void run() override { quote = m_provider.fetchQuote(m_symbol, &error); }

private:
  QuoteProvider &m_provider;
  QString m_symbol;
};

} // namespace

namespace {
class BackupStatusLabel : public QLabel {
public:
  explicit BackupStatusLabel(QWidget *parent) : QLabel(parent) {
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
  }
  QSize sizeHint() const override {
    const QMargins m = contentsMargins();
    return QSize(fontMetrics().horizontalAdvance(text()) + m.left() + m.right() + 2,
                 fontMetrics().height() + m.top() + m.bottom() + 2);
  }
  QSize minimumSizeHint() const override {
    const QSize s = sizeHint();
    return QSize(qMin(s.width(), theme::scaled(120)), s.height());
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    const QRect area = contentsRect();
    painter.setPen(property("backupWarning").toBool() ? QColor("#9b2c2c")
                                                      : palette().color(QPalette::WindowText));
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
  }
};
} // namespace

MainWindow::MainWindow(Database &db, QuoteService &quotes, QWidget *parent)
    : QMainWindow(parent), m_db(db), m_quotes(quotes) {
  theme::apply(this);
#ifndef Q_OS_MACOS
  // Keep the menu bar inside the window on Linux. A desktop global menu can
  // otherwise export it over DBus, where some panels do not display it.
  menuBar()->setNativeMenuBar(false);
#endif
  // The toolbar is always shown; no context menu may hide it.
  setContextMenuPolicy(Qt::PreventContextMenu);
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
  resize(1440, 800);

  auto *accountMenu = menuBar()->addMenu(QStringLiteral("&Account"));
  auto *newAccountAction = accountMenu->addAction(QStringLiteral("&New Account…"));
  newAccountAction->setObjectName(QStringLiteral("newAccountAction"));
  newAccountAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+N")));
  connect(newAccountAction, &QAction::triggered, this, &MainWindow::newAccount);
  m_editAccount = accountMenu->addAction(QStringLiteral("&Edit Account…"));
  m_editAccount->setObjectName(QStringLiteral("editAccountAction"));
  m_editAccount->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
  connect(m_editAccount, &QAction::triggered, this, &MainWindow::editAccount);
  m_deleteAccount = accountMenu->addAction(QStringLiteral("&Delete Account…"));
  m_deleteAccount->setObjectName(QStringLiteral("deleteAccountAction"));
  connect(m_deleteAccount, &QAction::triggered, this, &MainWindow::deleteAccount);
  accountMenu->addSeparator();
  auto *settingsAction = accountMenu->addAction(QStringLiteral("&Settings…"));
  settingsAction->setObjectName(QStringLiteral("settingsAction"));
  settingsAction->setMenuRole(QAction::PreferencesRole);
  connect(settingsAction, &QAction::triggered, this, &MainWindow::showSettings);
  accountMenu->addSeparator();
  auto *backupAction = accountMenu->addAction(QStringLiteral("&Back Up Now"));
  backupAction->setObjectName(QStringLiteral("backUpNowAction"));
  connect(backupAction, &QAction::triggered, this, &MainWindow::backUpNow);
  auto *restoreAction = accountMenu->addAction(QStringLiteral("&Restore from Backup…"));
  restoreAction->setObjectName(QStringLiteral("restoreBackupAction"));
  connect(restoreAction, &QAction::triggered, this, &MainWindow::restoreFromBackup);
  accountMenu->addSeparator();
  m_reconcile = accountMenu->addAction(QStringLiteral("&Reconcile…"));
  m_reconcile->setObjectName(QStringLiteral("reconcileAction"));
  connect(m_reconcile, &QAction::triggered, this, &MainWindow::reconcileAccount);
  m_reconcileHistory = accountMenu->addAction(QStringLiteral("Reconcile &History…"));
  m_holdings = accountMenu->addAction(QStringLiteral("&Holdings…"));
  m_holdings->setObjectName(QStringLiteral("holdingsAction"));
  m_holdings->setToolTip(QStringLiteral("Edit holdings: names, tickers, and manual prices."));
  connect(m_holdings, &QAction::triggered, this, &MainWindow::editHoldings);
  m_reconcileHistory->setObjectName(QStringLiteral("reconcileHistoryAction"));
  connect(m_reconcileHistory, &QAction::triggered, this, &MainWindow::showReconcileHistory);
  m_deletedEntries = accountMenu->addAction(QStringLiteral("&Deleted Entries…"));
  m_deletedEntries->setObjectName(QStringLiteral("deletedEntriesAction"));
  connect(m_deletedEntries, &QAction::triggered, this, &MainWindow::showDeletedEntries);

  auto *entryMenu = menuBar()->addMenu(QStringLiteral("&Entry"));
  m_newEntry = entryMenu->addAction(QStringLiteral("&New Entry…"));
  m_newEntry->setObjectName(QStringLiteral("newEntryAction"));
  m_newEntry->setShortcut(QKeySequence(QStringLiteral("Ctrl+N")));
  connect(m_newEntry, &QAction::triggered, this, &MainWindow::newEntry);
  auto *insertEntry = new QAction(this);
  insertEntry->setShortcut(QKeySequence(Qt::Key_Insert));
  insertEntry->setShortcutContext(Qt::WindowShortcut);
  addAction(insertEntry);
  connect(insertEntry, &QAction::triggered, this, &MainWindow::newEntry);
  m_editEntry = entryMenu->addAction(QStringLiteral("&Edit Entry…"));
  m_editEntry->setObjectName(QStringLiteral("editEntryAction"));
  connect(m_editEntry, &QAction::triggered, this, &MainWindow::editEntry);
  m_deleteEntry = entryMenu->addAction(QStringLiteral("&Delete Entry…"));
  m_deleteEntry->setObjectName(QStringLiteral("deleteEntryAction"));
  connect(m_deleteEntry, &QAction::triggered, this, &MainWindow::deleteEntry);
  m_entryHistory = entryMenu->addAction(QStringLiteral("&History…"));
  m_entryHistory->setObjectName(QStringLiteral("entryHistoryAction"));
  connect(m_entryHistory, &QAction::triggered, this, &MainWindow::showEntryHistory);

  auto *viewMenu = menuBar()->addMenu(QStringLiteral("&View"));
  viewMenu->setObjectName(QStringLiteral("viewMenu"));
  auto *fontMenu = viewMenu->addMenu(QStringLiteral("&Font Size"));
  fontMenu->setObjectName(QStringLiteral("fontSizeMenu"));
  auto *fontGroup = new QActionGroup(this);
  fontGroup->setExclusive(true);
  struct FontChoice {
    theme::FontSize size;
    const char *label;
    const char *name;
  };
  const FontChoice choices[] = {
      {theme::FontSize::Small, "&Small", "fontSizeSmall"},
      {theme::FontSize::Medium, "&Medium", "fontSizeMedium"},
      {theme::FontSize::Large, "&Large", "fontSizeLarge"},
  };
  for (const auto &choice : choices) {
    auto *action = fontMenu->addAction(QString::fromLatin1(choice.label));
    action->setObjectName(QString::fromLatin1(choice.name));
    action->setCheckable(true);
    action->setChecked(theme::fontSize() == choice.size);
    action->setData(static_cast<int>(choice.size));
    fontGroup->addAction(action);
    const auto size = choice.size;
    connect(action, &QAction::triggered, this, [this, size] { changeFontSize(static_cast<int>(size)); });
  }
  viewMenu->addSeparator();
  auto addZoom = [this, viewMenu](const QString &label, const QString &name, const QList<QKeySequence> &keys,
                                  auto handler) {
    auto *action = viewMenu->addAction(label);
    action->setObjectName(name);
    QList<QKeySequence> unique;
    for (const auto &key : keys)
      if (!key.isEmpty() && !unique.contains(key))
        unique << key;
    action->setShortcuts(unique);
    action->setShortcutContext(Qt::WindowShortcut);
    connect(action, &QAction::triggered, this, handler);
  };
  addZoom(QStringLiteral("Increase Font Size"), QStringLiteral("fontSizeIncrease"),
          {QKeySequence(QStringLiteral("Ctrl+=")), QKeySequence(Qt::CTRL | Qt::Key_Plus),
           QKeySequence(QStringLiteral("Ctrl+Shift+=")), QKeySequence(QKeySequence::ZoomIn)},
          [this] { changeFontSize(static_cast<int>(theme::fontSize()) + 1); });
  addZoom(QStringLiteral("Decrease Font Size"), QStringLiteral("fontSizeDecrease"),
          {QKeySequence(QStringLiteral("Ctrl+-")), QKeySequence(QKeySequence::ZoomOut)},
          [this] { changeFontSize(static_cast<int>(theme::fontSize()) - 1); });
  addZoom(QStringLiteral("Reset Font Size"), QStringLiteral("fontSizeReset"),
          {QKeySequence(QStringLiteral("Ctrl+0"))},
          [this] { changeFontSize(static_cast<int>(theme::FontSize::Medium)); });

  viewMenu->addSeparator();
  auto *oldest = viewMenu->addAction(QStringLiteral("&Oldest Entry"));
  m_oldestEntry = oldest;
  oldest->setObjectName(QStringLiteral("oldestEntryAction"));
  oldest->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Home));
  oldest->setShortcutContext(Qt::WindowShortcut);
  connect(oldest, &QAction::triggered, this, [this] { jumpRegister(false); });
  auto *newest = viewMenu->addAction(QStringLiteral("&Newest Entry"));
  m_newestEntry = newest;
  newest->setObjectName(QStringLiteral("newestEntryAction"));
  newest->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_End));
  newest->setShortcutContext(Qt::WindowShortcut);
  connect(newest, &QAction::triggered, this, [this] { jumpRegister(true); });

  auto *helpMenu = menuBar()->addMenu(QStringLiteral("&Help"));
  auto *checkUpdates = helpMenu->addAction(QStringLiteral("&Check for Updates…"));
  checkUpdates->setObjectName(QStringLiteral("checkForUpdatesAction"));
  m_updater = new Updater(this, this);
  connect(checkUpdates, &QAction::triggered, m_updater, &Updater::checkNow);
#if !defined(Q_OS_MACOS)
  connect(m_updater, &Updater::restartRequested, this, [this] {
    if (close())
      Updater::setRestartPending(true);
  });
#else
  connect(m_updater, &Updater::restartRequested, this, [this] {
    if (close()) {
      Updater::setRestartPending(true);
      QCoreApplication::quit();
    }
  });
#endif
  auto *startupCheck = helpMenu->addAction(QStringLiteral("Check for Updates at Startup"));
  startupCheck->setObjectName(QStringLiteral("checkUpdatesAtStartupAction"));
  startupCheck->setCheckable(true);
  startupCheck->setChecked(Updater::checkAtStartupEnabled());
  connect(startupCheck, &QAction::toggled, this, [](bool on) { Updater::setCheckAtStartupEnabled(on); });
  m_updater->scheduleStartupCheck();

  auto *toolbar = addToolBar(QStringLiteral("Main"));
  toolbar->setObjectName(QStringLiteral("mainToolBar"));
  toolbar->setMovable(false);
  toolbar->setFloatable(false);
  toolbar->setContextMenuPolicy(Qt::PreventContextMenu);
  toolbar->toggleViewAction()->setVisible(false);
  toolbar->addAction(newAccountAction);
  auto *summaryAction = toolbar->addAction(QStringLiteral("Summary"));
  connect(summaryAction, &QAction::triggered, this, &MainWindow::showSummary);
  auto *refreshAction = toolbar->addAction(QStringLiteral("Refresh Quotes"));
  connect(refreshAction, &QAction::triggered, this, [this] {
    m_refreshSummaryPending = true;
    m_refreshUpdated = 0;
    m_refreshFailed = 0;
    m_refreshErrors.clear();
    fetchSymbolsAsync(m_quotes.heldSymbols());
    if (!m_fetchRunning && m_fetchQueue.isEmpty())
      finishRefreshSummary();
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
  splitter->setSizes({theme::scaled(200), 1240});
  auto *central = new QWidget(this);
  auto *centralLayout = new QVBoxLayout(central);
  centralLayout->setContentsMargins(0, 0, 0, 0);
  centralLayout->setSpacing(0);
  splitter->setObjectName(QStringLiteral("mainSplitter"));

  auto *notice = new QFrame(central);
  notice->setObjectName(QStringLiteral("idleLockNotice"));
  auto *noticeLayout = new QHBoxLayout(notice);
  noticeLayout->setContentsMargins(theme::scaled(12), theme::scaled(8), theme::scaled(12), theme::scaled(8));
  m_idleNoticeLabel = new QLabel(notice);
  m_idleNoticeLabel->setObjectName(QStringLiteral("idleLockNoticeLabel"));
  auto *stay = new QPushButton(QStringLiteral("Stay Unlocked"), notice);
  stay->setObjectName(QStringLiteral("stayUnlockedButton"));
  noticeLayout->addWidget(m_idleNoticeLabel, 1);
  noticeLayout->addWidget(stay);
  connect(stay, &QPushButton::clicked, this, &MainWindow::stayUnlockedRequested);
  notice->hide();
  m_idleNotice = notice;

  m_serverBanner = new QLabel(central);
  m_serverBanner->setObjectName(QStringLiteral("serverBanner"));
  m_serverBanner->setWordWrap(true);
  m_serverBanner->setContentsMargins(8, 4, 8, 4);
  m_serverBanner->hide();
  centralLayout->addWidget(m_serverBanner);
  centralLayout->addWidget(notice);
  centralLayout->addWidget(splitter, 1);
  setCentralWidget(central);

  m_backupWarning = new BackupStatusLabel(this);
  m_backupWarning->setObjectName(QStringLiteral("backupFailureStatus"));
  m_backupWarning->setProperty("backupWarning", true);
  m_backupWarning->setText(QStringLiteral("Last backup failed — see Account > Settings > Backup"));
  statusBar()->addPermanentWidget(m_backupWarning);
  m_backupWarning->hide();

  m_lastBackup = new BackupStatusLabel(this);
  m_lastBackup->setObjectName(QStringLiteral("lastBackupStatus"));
  statusBar()->addPermanentWidget(m_lastBackup);
  updateBackupStatus();

  m_idleCountdown = new QLabel(this);
  m_idleCountdown->setObjectName(QStringLiteral("idleLockCountdown"));
  m_idleCountdown->setContentsMargins(theme::scaled(8), 0, theme::scaled(8), 0);
  m_idleCountdown->setToolTip(QStringLiteral("Time until zledger locks because of inactivity."));
  statusBar()->addPermanentWidget(m_idleCountdown);
  m_idleCountdown->hide();

  m_sidebar->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_sidebar, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
    QListWidgetItem *item = m_sidebar->itemAt(pos);
    QPoint global = m_sidebar->viewport()->mapToGlobal(pos);
    if (pos.x() < 0 || pos.y() < 0) {
      item = m_sidebar->currentItem();
      if (item)
        global = m_sidebar->viewport()->mapToGlobal(m_sidebar->visualItemRect(item).center());
    }
    if (item)
      showAccountContextMenu(item->data(Qt::UserRole).toLongLong(), global);
  });

  // Mark the quote line stale if a trading session ends while the window is open.
  auto *quoteClock = new QTimer(this);
  quoteClock->setObjectName(QStringLiteral("statusRefreshTimer"));
  quoteClock->setInterval(60 * 1000);
  connect(quoteClock, &QTimer::timeout, this, &MainWindow::updateQuoteStatus);
  connect(quoteClock, &QTimer::timeout, this, &MainWindow::updateBackupStatus);
  quoteClock->start();

  connect(m_sidebar, &QListWidget::currentRowChanged, this, [this](int row) {
    if (row < 0)
      return;
    const qint64 id = m_sidebar->item(row)->data(Qt::UserRole).toLongLong();
    if (id == 0)
      showSummary();
    else
      showAccount(id);
    updateEditActions();
  });
  refresh();
}

void MainWindow::setIdleCountdown(qint64 remainingMs) {
  remainingMs = qMax<qint64>(0, remainingMs);
  const qint64 seconds = (remainingMs + 999) / 1000;
  const QString text = remainingMs < 60000
                           ? QStringLiteral("Locks in %1 s").arg(seconds)
                           : QStringLiteral("Locks in %1 min").arg((remainingMs + 59999) / 60000);
  if (m_idleCountdown->text() != text)
    m_idleCountdown->setText(text);
  m_idleCountdown->show();
  if (remainingMs > 0 && remainingMs <= 60000) {
    m_idleNoticeLabel->setText(QStringLiteral("Locking in %1 s").arg(seconds));
    m_idleNotice->show();
  } else {
    m_idleNotice->hide();
  }
}

void MainWindow::clearIdleCountdown() {
  m_idleCountdown->clear();
  m_idleCountdown->hide();
  m_idleNoticeLabel->clear();
  m_idleNotice->hide();
}

void MainWindow::showSettings() {
  if (!m_db.isOpen())
    return;
  for (auto *existing : findChildren<QDialog *>(QStringLiteral("settingsDialog"))) {
    if (existing->isVisible() && !existing->property("settingsFinished").toBool()) {
      existing->raise();
      existing->activateWindow();
      return;
    }
  }
  // Owned by this window, so locking destroys the dialog along with the window.
  auto *dialog = new QDialog(this);
  dialog->setObjectName(QStringLiteral("settingsDialog"));
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowTitle(QStringLiteral("Settings"));
  dialog->setWindowModality(Qt::WindowModal);
  theme::apply(dialog);

  auto *layout = new QVBoxLayout(dialog);
  auto *security = new QGroupBox(QStringLiteral("Security"), dialog);
  security->setObjectName(QStringLiteral("securitySettings"));
  auto *form = new QFormLayout(security);
  auto *choices = new QComboBox(security);
  choices->setObjectName(QStringLiteral("idleLockMinutes"));
  for (const int minutes : Session::idleTimeoutChoices()) {
    const QString label = minutes == Session::kDefaultIdleMinutes
                              ? QStringLiteral("%1 minutes (default)").arg(minutes)
                              : QStringLiteral("%1 minutes").arg(minutes);
    choices->addItem(label, minutes);
  }
  choices->setCurrentIndex(choices->findData(Session::loadIdleTimeout(m_db)));
  auto *label = new QLabel(QStringLiteral("&Lock after:"), security);
  label->setBuddy(choices);
  form->addRow(label, choices);
  auto *explanation = new QLabel(
      QStringLiteral("zledger locks after this much time without keyboard or mouse activity. "
                     "This setting is saved in your encrypted ledger."),
      security);
  explanation->setWordWrap(true);
  form->addRow(explanation);
  auto *error = new QLabel(security);
  error->setObjectName(QStringLiteral("settingsError"));
  error->setWordWrap(true);
  error->hide();
  form->addRow(error);
  layout->addWidget(security);

  auto *backup = new QGroupBox(QStringLiteral("Backup"), dialog);
  backup->setObjectName(QStringLiteral("backupSettings"));
  auto *backupForm = new QFormLayout(backup);
  auto *folderRow = new QHBoxLayout;
  auto *folderEdit = new BackupFolderEdit(backup);
  folderEdit->setObjectName(QStringLiteral("backupFolder"));
  QString folderNote;
  folderEdit->setText(Backup::configuredFolder(m_db, QDir::homePath(), Backup::currentPlatform(), &folderNote));
  folderEdit->setCursorPosition(0);
  folderEdit->setMinimumWidth(theme::scaled(460));
  auto *choose = new QPushButton(QStringLiteral("&Choose…"), backup);
  choose->setObjectName(QStringLiteral("backupFolderChoose"));
  folderRow->addWidget(folderEdit, 1);
  folderRow->addWidget(choose);
  auto *folderLabel = new QLabel(QStringLiteral("Backup &folder:"), backup);
  folderLabel->setBuddy(folderEdit);
  backupForm->addRow(folderLabel, folderRow);
  if (!folderNote.isEmpty()) {
    auto *note = new QLabel(folderNote, backup);
    note->setObjectName(QStringLiteral("backupFolderNote"));
    note->setWordWrap(true);
    backupForm->addRow(note);
  }
  const QDateTime last = Backup::lastBackupUtc(m_db);
  auto *lastLabel = new QLabel(last.isValid() ? last.toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP"))
                                              : QStringLiteral("Never"),
                               backup);
  lastLabel->setObjectName(QStringLiteral("backupLastTime"));
  backupForm->addRow(QStringLiteral("Last backup:"), lastLabel);
  auto *backupNow = new QPushButton(QStringLiteral("Back &Up Now"), backup);
  backupNow->setObjectName(QStringLiteral("settingsBackUpNow"));
  backupForm->addRow(backupNow);
  auto *schedule = new QLabel(QStringLiteral("zledger also backs up when it closes or locks, if the ledger changed "
                                             "since the last backup, and once a day while it is open. "
                                             "It keeps the newest backup for each of the last 30 days and each of "
                                             "the last 12 months."),
                              backup);
  schedule->setWordWrap(true);
  backupForm->addRow(schedule);
  backupForm->addRow(makeBackupWarning(backup));
  if (Backup::liveDbInSyncedFolder(m_db.encryptedPath(), QDir::homePath())) {
    auto *synced = new QLabel(QStringLiteral("The live ledger is inside a synced folder (Box or CloudStorage). "
                                             "Move it to the local application data folder so syncing cannot "
                                             "damage it."),
                              backup);
    synced->setObjectName(QStringLiteral("liveDbSyncedWarning"));
    synced->setWordWrap(true);
    backupForm->addRow(synced);
  }
  auto *backupError = new QLabel(backup);
  backupError->setObjectName(QStringLiteral("backupSettingsError"));
  backupError->setTextFormat(Qt::PlainText);
  backupError->setWordWrap(true);
  backupError->hide();
  if (m_backups && !m_backups->automaticFailure().isEmpty()) {
    backupError->setText(QStringLiteral("Last automatic backup failed: %1").arg(m_backups->automaticFailure()));
    backupError->show();
  }
  backupForm->addRow(backupError);
  layout->addWidget(backup);
  connect(choose, &QPushButton::clicked, dialog, [dialog, folderEdit] {
    const QString dir = QFileDialog::getExistingDirectory(dialog, QStringLiteral("Backup Folder"), folderEdit->text());
    if (!dir.isEmpty())
      folderEdit->setText(dir);
    folderEdit->setCursorPosition(0);
  });
  auto saveFolder = std::make_shared<std::function<bool()>>();
  *saveFolder = [this, folderEdit, backupError]() -> bool {
    const QString folder = folderEdit->text().trimmed();
    const QString problem = Backup::folderProblem(folder, m_db.encryptedPath());
    if (!problem.isEmpty()) {
      backupError->setText(problem);
      backupError->show();
      return false;
    }
    QString note;
    const QString def = Backup::defaultFolder(QDir::homePath(), Backup::currentPlatform(), &note);
    if (!m_db.setSetting(QLatin1String(Backup::kFolderSetting), folder == def ? QStringLiteral("") : folder)) {
      backupError->setText(QStringLiteral("Couldn't save the backup folder. %1").arg(m_db.lastError()));
      backupError->show();
      return false;
    }
    backupError->hide();
    return true;
  };
  connect(backupNow, &QPushButton::clicked, dialog, [this, saveFolder, lastLabel] {
    if ((*saveFolder)()) {
      backUpNow();
      const QDateTime t = Backup::lastBackupUtc(m_db);
      if (t.isValid())
        lastLabel->setText(t.toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP")));
    }
  });

  auto *server = new QGroupBox(QStringLiteral("Server"), dialog);
  server->setObjectName(QStringLiteral("serverSettings"));
  auto *serverForm = new QFormLayout(server);
  const ServerConfig serverConfig = ServerConfig::load();
  auto *serverUrl = new QLineEdit(serverConfig.url, server);
  serverUrl->setObjectName(QStringLiteral("serverUrl"));
  serverUrl->setPlaceholderText(QStringLiteral("https://server-device.example.ts.net:8789"));
  serverForm->addRow(QStringLiteral("Server &URL:"), serverUrl);
  auto *serverDevice = new QLineEdit(serverConfig.device, server);
  serverDevice->setObjectName(QStringLiteral("serverDevice"));
  serverDevice->setPlaceholderText(QStringLiteral("a name for this device"));
  serverForm->addRow(QStringLiteral("&Device name:"), serverDevice);
  auto *serverCode = new QLineEdit(server);
  serverCode->setObjectName(QStringLiteral("serverPairingCode"));
  serverForm->addRow(QStringLiteral("Pairing &code:"), serverCode);
  auto *serverPassword = new QLineEdit(server);
  serverPassword->setObjectName(QStringLiteral("serverPassword"));
  serverPassword->setEchoMode(QLineEdit::Password);
  serverForm->addRow(QStringLiteral("Ledger &password:"), serverPassword);
  auto *serverTotp = new QLineEdit(server);
  serverTotp->setObjectName(QStringLiteral("serverTotp"));
  serverTotp->setPlaceholderText(QStringLiteral("only if two-factor sign-in is on"));
  serverForm->addRow(QStringLiteral("&Authenticator code:"), serverTotp);
  auto *serverButtons = new QHBoxLayout;
  auto *pairButton = new QPushButton(QStringLiteral("&Pair"), server);
  pairButton->setObjectName(QStringLiteral("serverPair"));
  auto *unpairButton = new QPushButton(QStringLiteral("&Unpair"), server);
  unpairButton->setObjectName(QStringLiteral("serverUnpair"));
  unpairButton->setEnabled(serverConfig.paired);
  serverButtons->addWidget(pairButton);
  serverButtons->addWidget(unpairButton);
  serverButtons->addStretch(1);
  serverForm->addRow(serverButtons);
  auto *serverStatus = new QLabel(serverConfig.paired
                                      ? QStringLiteral("Paired with %1 as %2. Restart zledger to use the server.")
                                            .arg(serverConfig.url, serverConfig.device)
                                      : QStringLiteral("Not paired. Run zledgerd pair on the server to get a pairing code."),
                                  server);
  serverStatus->setObjectName(QStringLiteral("serverStatus"));
  serverStatus->setWordWrap(true);
  serverForm->addRow(serverStatus);
  layout->addWidget(server);
  connect(pairButton, &QPushButton::clicked, dialog, [this, dialog, serverUrl, serverDevice, serverCode, serverPassword, serverTotp, serverStatus] {
    const QString url = serverUrl->text().trimmed();
    const QString device = serverDevice->text().trimmed();
    if (!url.startsWith(QStringLiteral("https://")) || device.isEmpty() || serverCode->text().trimmed().isEmpty() ||
        serverPassword->text().isEmpty()) {
      serverStatus->setText(QStringLiteral("Enter an https:// server URL, a device name, the pairing code, and the ledger password."));
      return;
    }
    ServerClient client{QUrl(url)};
    ServerReply st = client.status();
    if (!st.reached()) {
      serverStatus->setText(QStringLiteral("Cannot reach the server: %1").arg(st.error));
      return;
    }
    if (st.object.value(QStringLiteral("protocol")).toInt() != kClientProtocolVersion) {
      serverStatus->setText(QStringLiteral("Update zledger: the server speaks a different protocol."));
      return;
    }
    ServerReply r = client.pair(serverCode->text().trimmed(), device, serverPassword->text(), serverTotp->text().trimmed());
    if (!r.ok() && r.object.value(QStringLiteral("totp_required")).toBool() && serverTotp->text().trimmed().isEmpty()) {
      bool ok = false;
      const QString code = QInputDialog::getText(dialog, QStringLiteral("zledger"), QStringLiteral("Authenticator code:"),
                                                 QLineEdit::Normal, QString(), &ok);
      if (ok && !code.trimmed().isEmpty()) {
        serverTotp->setText(code.trimmed());
        // The pairing code is still valid: a missing authenticator code does not use it up.
        r = client.pair(serverCode->text().trimmed(), device, serverPassword->text(), code.trimmed());
      }
    }
    if (!r.ok()) {
      serverStatus->setText(QStringLiteral("Pairing failed: %1").arg(r.message()));
      return;
    }
    QString tokenError;
    if (!saveToken(client.token(), serverPassword->text(), &tokenError)) {
      serverStatus->setText(QStringLiteral("Paired, but the device token could not be saved: %1").arg(tokenError));
      return;
    }
    ServerConfig c;
    c.url = url;
    c.device = device;
    c.paired = true;
    c.save();
    serverPassword->clear();
    serverCode->clear();
    serverTotp->clear();
    serverStatus->setText(QStringLiteral("Paired. Restart zledger to use the server."));
    emit serverSettingsChanged();
  });
  connect(unpairButton, &QPushButton::clicked, dialog, [serverStatus, unpairButton] {
    ServerConfig::clear();
    unpairButton->setEnabled(false);
    serverStatus->setText(QStringLiteral("Unpaired. The offline copy was deleted. Restart zledger to use the local ledger."));
  });

  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  connect(dialog, &QDialog::finished, dialog, [dialog] {
    dialog->setProperty("settingsFinished", true);
    dialog->hide();
    dialog->deleteLater();
  });
  connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, choices, error, saveFolder] {
    const int minutes = choices->currentData().toInt();
    if (!Session::isValidIdleTimeout(minutes))
      return;
    if (!(*saveFolder)())
      return;
    const QString previous = m_db.setting(QStringLiteral("idle_lock_minutes"));
    if (!m_db.setSetting(QStringLiteral("idle_lock_minutes"), QString::number(minutes)) ||
        (m_db.isEncrypted() && !m_db.save(false))) {
      QString message = m_db.lastError();
      m_db.setSetting(QStringLiteral("idle_lock_minutes"),
                      previous.isEmpty() ? QString::number(Session::kDefaultIdleMinutes) : previous);
      error->setText(QStringLiteral("Couldn't save the setting. %1").arg(message));
      error->show();
      return;
    }
    dialog->accept();
    // May lock immediately if the new limit has already elapsed, destroying
    // this window. Do not use any members after emitting.
    emit idleLockSettingChanged(minutes);
  });
  dialog->setMinimumWidth(theme::scaled(760));
  dialog->show();
  // Word-wrapped labels in a form can be laid out too short at Large; give
  // each the height its wrapped text needs.
  for (QLabel *wrapped : dialog->findChildren<QLabel *>()) {
    if (wrapped->wordWrap() && wrapped->width() > 0)
      wrapped->setMinimumHeight(wrapped->heightForWidth(wrapped->width()));
  }
  dialog->adjustSize();
}

void MainWindow::setBackupScheduler(BackupScheduler *b) {
  disconnect(m_backupConnection);
  disconnect(m_backupDestroyed);
  m_backups = b;
  if (b) {
    m_backupConnection = connect(b, &BackupScheduler::backupFinished, this, [this](bool ok, const QString &) {
      updateBackupStatus();
      if (m_manualBackup)
        return;
      if (ok) {
        const QDateTime last = Backup::lastBackupUtc(m_db);
        const QDateTime when = last.isValid() ? last.toLocalTime() : QDateTime::currentDateTime();
        statusBar()->showMessage(QStringLiteral("Automatic backup saved %1").arg(when.toString(QStringLiteral("h:mm AP"))),
                                 5000);
      }
    });
    m_backupDestroyed = connect(b, &QObject::destroyed, this, [this] { m_backups = nullptr; });
  }
  updateBackupStatus();
}

void MainWindow::updateBackupStatus() {
  if (!m_lastBackup || !m_backupWarning)
    return;
  const QDateTime last = Backup::lastBackupUtc(m_db);
  QString value = QStringLiteral("never");
  QString tip = QStringLiteral("No backup has been made yet.");
  if (last.isValid()) {
    const qint64 seconds = last.secsTo(QDateTime::currentDateTimeUtc());
    const qint64 minutes = seconds / 60;
    const qint64 hours = minutes / 60;
    const qint64 days = hours / 24;
    if (minutes < 1)
      value = QStringLiteral("just now");
    else if (minutes < 60)
      value = minutes == 1 ? QStringLiteral("1 minute ago") : QStringLiteral("%1 minutes ago").arg(minutes);
    else if (hours < 24)
      value = hours == 1 ? QStringLiteral("1 hour ago") : QStringLiteral("%1 hours ago").arg(hours);
    else if (days < 7)
      value = days == 1 ? QStringLiteral("1 day ago") : QStringLiteral("%1 days ago").arg(days);
    else
      value = last.toLocalTime().toString(QStringLiteral("MMM d, yyyy"));
    tip = QStringLiteral("Last successful backup: %1")
              .arg(last.toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP")));
  }
  m_lastBackup->setContentsMargins(theme::scaled(8), 0, theme::scaled(8), 0);
  m_backupWarning->setContentsMargins(theme::scaled(8), 0, theme::scaled(8), 0);
  m_lastBackup->setText(QStringLiteral("Last backup: %1").arg(value));
  m_lastBackup->setToolTip(tip);
  m_lastBackup->updateGeometry();

  const QString failure = m_backups ? m_backups->automaticFailure() : QString();
  m_backupWarning->setToolTip(failure.isEmpty() ? QString() : backupToolTip(failure));
  m_backupWarning->setVisible(!failure.isEmpty());
  m_backupWarning->updateGeometry();
}

void MainWindow::backUpNow() {
  QString path, error;
  bool ok = false;
  const bool canBackUp = m_backups ? m_backups->canBackUp() : (m_db.isEncrypted() && m_db.isOpen());
  if (!canBackUp) {
    error = QStringLiteral("The ledger is not open. Sign in and try again.");
  } else {
    m_manualBackup = true;
    ok = m_backups ? m_backups->backUpNow(&path, &error) : BackupScheduler(m_db).backUpNow(&path, &error);
    m_manualBackup = false;
  }
  updateBackupStatus();

  // Show the result above Settings when the backup was started there.
  QWidget *parent = this;
  if (auto *settings = findChild<QDialog *>(QStringLiteral("settingsDialog")); settings && settings->isVisible())
    parent = settings;

  if (ok) {
    QDateTime written = Backup::fileNameTime(QFileInfo(path).fileName());
    if (!written.isValid())
      written = Backup::lastBackupUtc(m_db).toLocalTime();
    const QString message = QStringLiteral("Backup saved %1").arg(written.toLocalTime().toString(QStringLiteral("h:mm AP")));
    statusBar()->showMessage(message, 5000);
    QPointer<QDialog> dialog = makeBackupSavedDialog(parent, path, written, m_backupFolderOpener);
    QPointer<MainWindow> guard(this);
    dialog->exec();
    delete dialog.data();
    if (guard)
      statusBar()->showMessage(message, 5000);
  } else {
    statusBar()->showMessage(QStringLiteral("Backup failed"), 5000);
    QPointer<QDialog> dialog = makeBackupFailedDialog(parent, error);
    dialog->exec();
    delete dialog.data();
  }
}

void MainWindow::restoreFromBackup() {
  if (refuseReadOnly())
    return;
  if (!m_db.isEncrypted() || !m_db.isOpen())
    return;
  QString message;
  const bool restored = runRestoreDialog(this, m_db, &message);
  if (!message.isEmpty()) {
    if (restored)
      QMessageBox::information(this, QStringLiteral("Restore from Backup"), message);
    else
      QMessageBox::warning(this, QStringLiteral("Restore from Backup"), message);
  }
  if (restored) {
    m_activeRegister = 0;
    m_registerViews.clear();
    ++m_registerGeneration;
    emit ledgerRestored();
    refresh();
    showSummary();
  }
}

MainWindow::~MainWindow() {
  disconnect(m_backupConnection);
  disconnect(m_backupDestroyed);
  m_fetchQueue.clear();
  if (m_fetchThread) {
    disconnect(m_fetchThread, nullptr, this, nullptr);
    m_quotes.provider().cancel();
    m_fetchThread->wait();
    delete m_fetchThread;
    m_fetchThread = nullptr;
    m_quotes.provider().resetCancel();
  }
}

QWidget *MainWindow::buildSummaryPage() {
  auto *page = new QWidget(this);
  page->setObjectName(QStringLiteral("summaryPage"));
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(18, 14, 18, 14);
  auto *title = new QLabel(QStringLiteral("<h2>Summary</h2>"), page);
  layout->addWidget(title);
  auto *hint = new QLabel(QStringLiteral("Values are read-only. Double-click an account to edit its settings."), page);
  hint->setObjectName(QStringLiteral("summaryHint"));
  layout->addWidget(hint);

  m_emptyHint = new QLabel(QStringLiteral("No accounts yet. Add one with Account > New Account"), page);
  m_emptyHint->setObjectName(QStringLiteral("emptyAccountsHint"));
  m_emptyHint->setWordWrap(true);
  layout->addWidget(m_emptyHint);

  m_summaryTable = readOnlyTable({QStringLiteral("Account"), QStringLiteral("Type"), QStringLiteral("Value")}, page);
  m_summaryTable->setObjectName(QStringLiteral("summaryTable"));
  connect(m_summaryTable, &QTableWidget::currentCellChanged, this,
          [this](int, int, int, int) {
            if (m_pages->currentWidget() && m_pages->currentWidget()->objectName() == QLatin1String("summaryPage")) {
              updateMoveActions();
              updateEditActions();
            }
          });
  connect(m_summaryTable, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
    if (row >= 0 && m_summaryTable->item(row, 0))
      editAccountById(m_summaryTable->item(row, 0)->data(kAccountIdRole).toLongLong());
  });
  m_summaryTable->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_summaryTable, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
    QTableWidgetItem *item = m_summaryTable->itemAt(pos);
    QPoint global = m_summaryTable->viewport()->mapToGlobal(pos);
    if (pos.x() < 0 || pos.y() < 0) {
      item = m_summaryTable->currentItem();
      if (item)
        global = m_summaryTable->viewport()->mapToGlobal(m_summaryTable->visualItemRect(item).center());
    }
    if (!item)
      return;
    const int row = item->row();
    const qint64 id = m_summaryTable->item(row, 0)->data(kAccountIdRole).toLongLong();
    m_summaryTable->setCurrentCell(row, item->column());
    m_summaryTable->selectRow(row);
    showAccountContextMenu(id, global);
  });
  layout->addWidget(m_summaryTable);

  m_total = new QLabel(page);
  m_total->setObjectName(QStringLiteral("summaryTotal"));
  QFont f = theme::font();
  f.setBold(true);
  f.setPointSizeF(f.pointSizeF() * 1.2);
  m_total->setFont(f);
  theme::applyMoneyFont(m_total);
  m_total->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  layout->addWidget(m_total);

  m_quoteStatus = new QLabel(page);
  m_quoteStatus->setObjectName(QStringLiteral("quoteStatus"));
  m_quoteStatus->setTextFormat(Qt::PlainText);
  m_quoteStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  m_quoteStatus->hide();
  layout->addWidget(m_quoteStatus);
  return page;
}

QWidget *MainWindow::buildAccountPage(const Account &a) {
  const bool card = isCreditCard(a.type);
  const bool bank = a.type == AccountType::Bank || card;
  auto *page = new QWidget(this);
  page->setObjectName(card ? QStringLiteral("creditCardPage")
                           : bank ? QStringLiteral("bankPage") : QStringLiteral("brokeragePage"));
  page->setProperty("accountId", a.id);
  page->setAutoFillBackground(true);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(18, 14, 18, 14);
  auto *header = new QLabel(QStringLiteral("<h2>%1</h2><p>%2 account &nbsp; %5: %3 &nbsp; Opening balance date: %4</p>")
                                .arg(a.name.toHtmlEscaped(), accountTypeLabel(a.type),
                                     card ? (a.startingBalance > 0 ? formatCents(a.startingBalance) : formatOwed(a.startingBalance)).toHtmlEscaped()
                                          : theme::amountHtml(a.startingBalance),
                                     a.openingDate.toString(Qt::ISODate),
                                     card ? QStringLiteral("Opening balance owed") : QStringLiteral("Starting balance")),
                            page);
  header->setObjectName(QStringLiteral("accountHeader"));
  theme::applyMoneyFont(header); // shows the starting balance
  header->setProperty("accountType", accountTypeName(a.type));
  header->setWordWrap(true);
  auto *headerBar = new QWidget(page);
  headerBar->setObjectName(QStringLiteral("accountHeaderBar"));
  headerBar->setProperty("accountType", accountTypeName(a.type));
  headerBar->setAttribute(Qt::WA_StyledBackground, true);
  auto *headerLayout = new QHBoxLayout(headerBar);
  headerLayout->setContentsMargins(0, 0, 12, 0);
  headerLayout->addWidget(header, 1);
  auto *editButton = new QPushButton(QStringLiteral("Edit Account…"), headerBar);
  editButton->setObjectName(QStringLiteral("editAccountButton"));
  editButton->setToolTip(QStringLiteral("Edit the account name and starting balance (Ctrl+E)"));
  headerLayout->addWidget(editButton, 0, Qt::AlignVCenter);
  const qint64 accountId = a.id;
  connect(editButton, &QPushButton::clicked, this, [this, accountId] { editAccountById(accountId); });
  layout->addWidget(headerBar);

  if (card) {
    auto *t = readOnlyTable({QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Payee/Description"),
                             QStringLiteral("Charge"), QStringLiteral("Payment/Credit"), QStringLiteral("C"),
                             QStringLiteral("Notes"), QStringLiteral("Balance Owed")},
                            page);
    t->setObjectName(QStringLiteral("creditCardEntries"));
    const auto entries = m_db.bankEntries(a.id);
    const auto running = runningBalances(a, entries);
    for (int i = 0; i < entries.size(); ++i) {
      const auto &e = entries.at(i);
      t->insertRow(i);
      t->setItem(i, 0, ro(e.date.toString(Qt::ISODate)));
      t->item(i, 0)->setData(kEntryIdRole, e.id);
      t->setItem(i, 1, ro(creditCardKindLabel(e.type)));
      t->setItem(i, 2, ro(e.description));
      // The stored amount is the change in the amount owed: positive amounts
      // are charges, negative amounts are payments and credits.
      t->setItem(i, 3, e.amount > 0 ? money(e.amount) : ro(QString()));
      t->setItem(i, 4, e.amount < 0 ? money(-e.amount) : ro(QString()));
      t->setItem(i, 5, markerItem(e));
      QString notes = e.notes;
      if (!e.number.isEmpty())
        notes = QStringLiteral("#") + e.number + (notes.isEmpty() ? QString() : QStringLiteral(" ") + notes);
      if (e.transferId)
        notes += (notes.isEmpty() ? QString() : QStringLiteral(" ")) + QStringLiteral("[transfer %1]").arg(*e.transferId);
      t->setItem(i, 6, ro(notes));
      t->setItem(i, 7, owed(running.at(i)));
    }
    {
      QVector<QDate> dates;
      for (const auto &e : entries)
        dates << e.date;
      addOpeningRow(t, a, dates);
    }
    t->horizontalHeaderItem(3)->setToolTip(QStringLiteral("Charges, fees and interest: these increase the amount owed."));
    t->horizontalHeaderItem(4)->setToolTip(QStringLiteral("Payments and refunds: these decrease the amount owed."));
    t->horizontalHeaderItem(5)->setToolTip(
        QStringLiteral("Blank: not cleared. c: cleared, not yet reconciled. R: reconciled."));
    t->horizontalHeaderItem(7)->setToolTip(
        QStringLiteral("Amount owed after this entry. Credit means the card is overpaid."));
    connect(t, &QTableWidget::cellDoubleClicked, this, [this](int, int) { editEntry(); });
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(t, &QWidget::customContextMenuRequested, this,
            [this, t](const QPoint &pos) { showRegisterContextMenu(t, pos); });
    layout->addWidget(t);
  } else if (bank) {
    auto *t = readOnlyTable({QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Number"),
                             QStringLiteral("Description"), QStringLiteral("Amount"), QStringLiteral("C"),
                             QStringLiteral("Category"), QStringLiteral("Notes"),
                             QStringLiteral("Balance")},
                            page);
    t->setObjectName(QStringLiteral("bankEntries"));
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
      t->setItem(i, kMarkerColumn, markerItem(e));
      t->setItem(i, 6, ro(e.category));
      QString notes = e.notes;
      if (e.transferId)
        notes += (notes.isEmpty() ? QString() : QStringLiteral(" ")) + QStringLiteral("[transfer %1]").arg(*e.transferId);
      t->setItem(i, 7, ro(notes));
      t->setItem(i, 8, money(running.at(i)));
      t->item(i, 0)->setData(kEntryIdRole, e.id);
    }
    {
      QVector<QDate> dates;
      for (const auto &e : entries)
        dates << e.date;
      addOpeningRow(t, a, dates);
    }
    t->horizontalHeaderItem(kMarkerColumn)->setToolTip(
        QStringLiteral("Blank: not cleared. c: cleared, not yet reconciled. R: reconciled."));
    connect(t, &QTableWidget::cellDoubleClicked, this, [this](int, int) { editEntry(); });
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(t, &QWidget::customContextMenuRequested, this,
            [this, t](const QPoint &pos) { showRegisterContextMenu(t, pos); });
    layout->addWidget(t);
  } else {
    auto *t = readOnlyTable({QStringLiteral("Date"), QStringLiteral("Type"), QStringLiteral("Description"),
                             QStringLiteral("Symbol"), QStringLiteral("Shares"), QStringLiteral("Price"),
                             QStringLiteral("Cost Basis"), QStringLiteral("Fees"), QStringLiteral("Cash Amount"),
                             QStringLiteral("Notes"), QStringLiteral("Balance")},
                            page);
    t->setObjectName(QStringLiteral("brokerageEntries"));
    const auto entries = m_db.brokerageEntries(a.id);
    const auto running = brokerageRunningCash(a, entries);
    for (int i = 0; i < entries.size(); ++i) {
      const auto &e = entries.at(i);
      t->insertRow(i);
      t->setItem(i, 0, ro(e.date.toString(Qt::ISODate)));
      t->item(i, 0)->setData(kEntryIdRole, e.id);
      t->setItem(i, 1, ro(e.type));
      t->setItem(i, 2, ro(e.description));
      t->setItem(i, 3, ro(e.symbol.isEmpty() ? e.holdingName : e.symbol));
      t->setItem(i, 4, ro(formatSharesE6(e.shares), Qt::AlignRight | Qt::AlignVCenter));
      auto *priceItem = ro(e.pricePerShare ? formatPriceE4(*e.pricePerShare) : QString(),
                           Qt::AlignRight | Qt::AlignVCenter);
      priceItem->setData(theme::kMoneyTextRole, true);
      t->setItem(i, 5, priceItem);
      t->setItem(i, 6, money(e.costBasis));
      t->setItem(i, 7, money(e.fees));
      if (e.cashAmount)
        t->setItem(i, 8, money(*e.cashAmount));
      else
        t->setItem(i, 8, ro(QString()));
      t->setItem(i, 9, ro(e.notes));
      t->setItem(i, 10, money(running.at(i)));
    }
    {
      QVector<QDate> dates;
      for (const auto &e : entries)
        dates << e.date;
      addOpeningRow(t, a, dates);
    }
    connect(t, &QTableWidget::cellDoubleClicked, this, [this](int, int) { editEntry(); });
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(t, &QWidget::customContextMenuRequested, this,
            [this, t](const QPoint &pos) { showRegisterContextMenu(t, pos); });
    layout->addWidget(t);

    const auto holdings = positions(entriesFromOpening(a, entries));
    if (!holdings.isEmpty()) {
      auto *holdingsLabel = new QLabel(page);
      holdingsLabel->setObjectName(QStringLiteral("holdingsSummary"));
      theme::applyMoneyFont(holdingsLabel); // share prices and market values
      QStringList lines;
      QStringList holdingTips;
      Valuator valuator(m_db, m_quotes);
      const AccountValue value = valuator.valueAccount(a, QDateTime::currentDateTimeUtc());
      for (const HoldingValue &h : value.holdings) {
        QString price = h.price.hasPrice() ? formatPriceE4(h.price.price) : QStringLiteral("price missing");
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const QString failure = m_quotes.refreshFailure(h.position.symbol);
        const bool stale = quoteOlderThanOneSession(h.price, now) || !failure.isEmpty();
        QString freshness;
        if (h.position.manual) {
          const QString asOf = h.position.manualPriceAsOf.isValid()
                                   ? h.position.manualPriceAsOf.toString(Qt::ISODate)
                                   : QString();
          if (h.price.source == ResolvedPrice::Source::Manual) {
            freshness = asOf.isEmpty() ? QStringLiteral("manual") : QStringLiteral("manual, as of %1").arg(asOf);
            holdingTips << (asOf.isEmpty() ? QStringLiteral("%1: price entered by hand.").arg(h.position.label())
                                          : QStringLiteral("%1: price entered by hand on %2.").arg(h.position.label(), asOf));
          } else if (h.price.source == ResolvedPrice::Source::CostBasis) {
            freshness = QStringLiteral("manual, no price yet (at cost)");
            holdingTips << QStringLiteral("%1: manual holding with no manual price yet; valued at its cost per share.")
                               .arg(h.position.label());
          } else {
            freshness = QStringLiteral("manual, no price yet");
            holdingTips << QStringLiteral("%1: manual holding with no price yet. Use Account > Holdings to enter one.")
                               .arg(h.position.label());
          }
        } else if (h.price.source == ResolvedPrice::Source::CostBasis)
          freshness = QStringLiteral("cost basis, stale");
        else if (!h.price.hasPrice())
          freshness = QStringLiteral("no quote");
        else
          freshness = QStringLiteral("as of %1, %2")
                          .arg(priceTimeText(h.price), stale ? QStringLiteral("stale") : QStringLiteral("fresh"));
        lines << QStringLiteral("%1: %2 shares at %3 = %4 — %5")
                     .arg(h.position.label(), formatSharesE6(h.position.shares), price,
                          h.price.hasPrice() ? formatCents(h.marketValue) : QStringLiteral("—"), freshness);
        if (h.position.manual)
          continue;
        if (!failure.isEmpty())
          holdingTips << QStringLiteral("%1: the last refresh failed: %2. The last known price is carried forward.")
                             .arg(h.position.symbol, failure);
        else if (stale && h.price.hasPrice())
          holdingTips << QStringLiteral("%1: no market price from the last trading session. The last known price is carried forward.")
                             .arg(h.position.symbol);
      }
      holdingsLabel->setText(QStringLiteral("Holdings\n") + lines.join(QLatin1Char('\n')));
      holdingsLabel->setTextFormat(Qt::PlainText);
      if (!holdingTips.isEmpty())
        holdingsLabel->setToolTip(QStringLiteral("<qt>%1</qt>")
                                      .arg(holdingTips.join(QLatin1Char('\n')).toHtmlEscaped().replace(
                                          QLatin1Char('\n'), QStringLiteral("<br>"))));
      layout->addWidget(holdingsLabel);
    }
  }
  for (auto *table : page->findChildren<QTableWidget *>()) {
    theme::fitRegisterColumns(table, card ? 2 : bank ? 3 : 2);
  }
  auto *note = new QLabel(QStringLiteral("Ctrl+N or Insert adds an entry. Double-click an entry to edit it."), page);
  note->setObjectName(QStringLiteral("accountNote"));
  if (card) {
    note->setWordWrap(true);
    note->setText(QStringLiteral("Ctrl+N or Insert adds an entry. Double-click an entry to edit it. "
                                 "Charge and Fee/Interest increase the balance owed; Payment and Refund decrease it. "
                                 "C: blank = not cleared, c = cleared, R = reconciled."));
  } else if (bank)
    note->setText(QStringLiteral("Ctrl+N or Insert adds an entry. Double-click an entry to edit it. "
                                 "C: blank = not cleared, c = cleared, R = reconciled."));
  layout->addWidget(note);
  return page;
}

void MainWindow::refresh() {
  saveRegisterView();
  const qint64 previous = m_sidebar->currentItem() ? m_sidebar->currentItem()->data(Qt::UserRole).toLongLong() : 0;
  m_loading = true;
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
    const bool card = isCreditCard(v.account.type);
    const bool bank = v.account.type == AccountType::Bank;
    m_summaryTable->insertRow(row);
    auto *accountItem = ro(v.account.name);
    accountItem->setData(kAccountIdRole, v.account.id);
    m_summaryTable->setItem(row, 0, accountItem);
    m_summaryTable->setItem(row, 1, ro(accountTypeLabel(v.account.type)));
    if (card) {
      // A liability: show the amount owed in words, not as a negative number.
      auto *value = ro(formatOwed(v.value), Qt::AlignRight | Qt::AlignVCenter);
      value->setData(theme::kMoneyTextRole, true);
      value->setToolTip(QStringLiteral("Amount owed on this credit card. It is subtracted in the net worth."));
      m_summaryTable->setItem(row, 2, value);
    } else {
      m_summaryTable->setItem(row, 2, money(v.value));
    }
    m_summaryTable->item(row, 0)->setData(theme::kAccentRole, theme::accountAccent(v.account.type));
    m_summaryTable->item(row, 1)->setBackground(QColor(QLatin1String(
        card ? kCreditCardColor : bank ? kBankColor : kBrokerageColor)));
    ++row;

    QWidget *page = buildAccountPage(v.account);
    m_pages->addWidget(page);
    auto *item = new QListWidgetItem(v.account.name, m_sidebar);
    item->setData(Qt::UserRole, v.account.id);
    item->setData(theme::kAccentRole, theme::accountAccent(v.account.type));
  }
  if (s.hasCreditCards) {
    const auto addTotalRow = [&](const QString &label, QTableWidgetItem *value) {
      m_summaryTable->insertRow(row);
      auto *name = ro(label);
      QFont f = theme::font();
      f.setBold(true);
      name->setFont(f);
      value->setFont(f);
      m_summaryTable->setItem(row, 0, name);
      m_summaryTable->setItem(row, 1, ro(QString()));
      m_summaryTable->setItem(row, 2, value);
      ++row;
    };
    addTotalRow(QStringLiteral("Assets (bank and brokerage)"), money(s.assets));
    auto *owedItem = ro(formatOwed(s.liabilities), Qt::AlignRight | Qt::AlignVCenter);
    owedItem->setData(theme::kMoneyTextRole, true);
    owedItem->setToolTip(QStringLiteral("Total owed on credit cards. It is subtracted from assets to give the net worth."));
    addTotalRow(QStringLiteral("Liabilities (credit cards)"), owedItem);
  }
  m_sidebar->blockSignals(false);
  m_summaryTable->setColumnWidth(0, theme::scaled(240));
  m_summaryTable->setColumnWidth(1, theme::scaled(130));
  m_summaryTable->setColumnWidth(2, theme::scaled(180));
  m_emptyHint->setVisible(s.accounts.isEmpty());

  QString total = s.hasCreditCards ? QStringLiteral("Net worth = %1").arg(formatCents(s.total))
                                   : QStringLiteral("Total = %1").arg(formatCents(s.total));
  if (s.incomplete)
    total += QStringLiteral("  (incomplete: a holding has no known price)");
  m_total->setText(total);
  theme::markNegative(m_total, s.total);
  m_summarySnapshot = s;
  updateQuoteStatus();

  int select = 0;
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == previous)
      select = i;
  }
  m_sidebar->setCurrentRow(select);
  if (select == 0)
    showSummary();
  else
    showAccount(previous);
  m_loading = false;
  updateMoveActions();
  updateEditActions();
  updateBackupStatus();
}

void MainWindow::changeFontSize(int size) {
  const double before = theme::scaleFactor();
  const auto target = static_cast<theme::FontSize>(qBound(0, size, 2));
  theme::setFontSize(target);
  const double after = theme::scaleFactor();
  const auto actions = findChildren<QAction *>();
  for (QAction *action : actions) {
    if (action->objectName().startsWith(QLatin1String("fontSize")) && action->isCheckable())
      action->setChecked(action->data().toInt() == static_cast<int>(target));
  }
  if (before == after)
    return;
  if (auto *splitter = centralWidget()->findChild<QSplitter *>(QStringLiteral("mainSplitter"))) {
    QList<int> sizes = splitter->sizes();
    if (sizes.size() == 2 && sizes.at(0) > 0) {
      const int total = sizes.at(0) + sizes.at(1);
      const int side = qMin(total / 2, qRound(sizes.at(0) * after / before));
      splitter->setSizes({side, total - side});
    }
  }
  refresh();
}

void MainWindow::warnIfBeforeOpening(qint64 accountId, QDate date) {
  const auto a = m_db.account(accountId);
  if (a && beforeOpening(*a, date)) {
    statusBar()->showMessage(
        QStringLiteral("Warning: saved an entry dated %1, before the opening balance date (%2). "
                       "It is not added to the balance.")
            .arg(date.toString(Qt::ISODate), a->openingDate.toString(Qt::ISODate)),
        15000);
  } else {
    statusBar()->clearMessage();
  }
}

void MainWindow::updateQuoteStatus() {
  const SummaryQuoteStatus status = summaryQuoteStatus(m_summarySnapshot, m_quotes, QDateTime::currentDateTimeUtc());
  m_quoteStatus->setText(status.text);
  m_quoteStatus->setToolTip(status.toolTip);
  m_quoteStatus->setProperty("stale", status.stale);
  theme::repolish(m_quoteStatus);
  m_quoteStatus->setVisible(status.visible);
}

void MainWindow::moveSelected(int direction) {
  if (refuseReadOnly())
    return;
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

void MainWindow::updateEditActions() {
  const bool hasAccount = selectedAccount() != 0;
  m_editAccount->setEnabled(hasAccount);
  m_deleteAccount->setEnabled(hasAccount);
  const bool onAccount = m_pages->currentIndex() > 0;
  m_oldestEntry->setEnabled(onAccount);
  m_newestEntry->setEnabled(onAccount);
  m_newEntry->setEnabled(onAccount);
  m_editEntry->setEnabled(onAccount && selectedEntryId() != 0);
  m_deleteEntry->setEnabled(onAccount && selectedEntryId() != 0);
  m_entryHistory->setEnabled(onAccount && selectedEntryId() != 0);
  m_deletedEntries->setEnabled(hasAccount);
  const qint64 id = selectedAccount();
  const auto account = id != 0 ? m_db.account(id) : std::nullopt;
  const bool bank = account && usesBankEntries(account->type);
  m_reconcile->setEnabled(bank);
  m_reconcileHistory->setEnabled(bank);
  m_holdings->setEnabled(onAccount && !bank);
}

void MainWindow::saveRegisterView() {
  if (m_activeRegister == 0)
    return;
  QTableWidget *t = currentEntryTable();
  auto it = m_registerViews.find(m_activeRegister);
  if (t && it != m_registerViews.end() && !it->pending) {
    RegisterView &v = *it;
    v.mode = RegisterView::Mode::Restore;
    v.vertical = t->verticalScrollBar()->value();
    v.horizontal = t->horizontalScrollBar()->value();
    v.atBottom = v.vertical > 0 && v.vertical == t->verticalScrollBar()->maximum();
    v.entryId = 0;
    v.opening = false;
    v.selected = false;
    v.column = qMax(0, t->currentColumn());
    const int row = t->currentRow();
    if (row >= 0 && t->item(row, 0)) {
      const auto *item = t->item(row, 0);
      v.entryId = item->data(kEntryIdRole).toLongLong();
      v.opening = item->data(theme::kOpeningRole).toBool();
      v.selected = t->selectionModel()->isRowSelected(row, QModelIndex());
    }
  }
  m_activeRegister = 0;
  ++m_registerGeneration;
}

void MainWindow::applyRegisterView() {
  QTableWidget *t = currentEntryTable();
  if (!t || m_activeRegister == 0 || !m_registerViews.contains(m_activeRegister))
    return;
  const RegisterView v = m_registerViews.value(m_activeRegister);
  if (t->rowCount() == 0)
    return;
  t->doItemsLayout();
  const int opening = t->property("openingRow").toInt();

  if (v.mode == RegisterView::Mode::Newest) {
    const int row = t->rowCount() - 1; // newest counted entry, or the opening balance
    selectRegisterRow(t, row);
    t->scrollToBottom();
    showRegisterBalance(t, row);
  } else if (v.mode == RegisterView::Mode::Oldest) {
    const int row = opening + 1 < t->rowCount() ? opening + 1 : opening;
    selectRegisterRow(t, row);
    scrollRegisterTo(t, opening, QAbstractItemView::PositionAtTop);
  } else {
    int row = v.opening ? opening : registerRow(t, v.entryId);
    if (v.mode == RegisterView::Mode::Entry) {
      if (row < 0)
        return;
      selectRegisterRow(t, row);
      scrollRegisterTo(t, row, QAbstractItemView::EnsureVisible);
    } else {
      selectRegisterRow(t, row, v.column, v.selected);
      t->verticalScrollBar()->setValue(v.atBottom ? t->verticalScrollBar()->maximum() : v.vertical);
      t->horizontalScrollBar()->setValue(v.horizontal);
    }
  }
  updateEditActions();
}

void MainWindow::scheduleRegisterView() {
  QTableWidget *t = currentEntryTable();
  if (!t || m_activeRegister == 0)
    return;
  const quint64 generation = ++m_registerGeneration;
  QTimer::singleShot(0, this, [this, t, generation] {
    if (generation != m_registerGeneration || currentEntryTable() != t || !isVisible())
      return;
    applyRegisterView();
    m_registerViews[m_activeRegister].pending = false;
  });
}

void MainWindow::showEvent(QShowEvent *event) {
  QMainWindow::showEvent(event);
  if (m_activeRegister != 0 && m_registerViews.value(m_activeRegister).pending)
    scheduleRegisterView();
}

void MainWindow::revealEntry(qint64 accountId, qint64 entryId) {
  saveRegisterView();
  RegisterView v = m_registerViews.value(accountId);
  v.mode = RegisterView::Mode::Entry;
  v.pending = true;
  v.entryId = entryId;
  v.opening = false;
  v.selected = true;
  v.column = 0;
  m_registerViews.insert(accountId, v);
  showAccount(accountId);
}

void MainWindow::jumpRegister(bool newest) {
  QTableWidget *t = currentEntryTable();
  if (!t || m_activeRegister == 0)
    return;
  RegisterView &v = m_registerViews[m_activeRegister];
  v.mode = newest ? RegisterView::Mode::Newest : RegisterView::Mode::Oldest;
  v.pending = true;
  applyRegisterView();
  scheduleRegisterView();
}

void MainWindow::showSummary() {
  saveRegisterView();
  m_pages->setCurrentIndex(0);
  updateMoveActions();
  updateEditActions();
  setWindowTitle(QStringLiteral("zledger %1 — Summary").arg(QLatin1String(kVersionString)));
}

void MainWindow::showAccount(qint64 accountId) {
  for (int i = 0; i < m_sidebar->count(); ++i) {
    if (m_sidebar->item(i)->data(Qt::UserRole).toLongLong() == accountId) {
      m_sidebar->blockSignals(true);
      m_sidebar->setCurrentRow(i);
      m_sidebar->blockSignals(false);
      if (m_activeRegister == accountId && m_pages->currentIndex() == i) {
        updateMoveActions();
        updateEditActions();
        return;
      }
      saveRegisterView();
      m_pages->setCurrentIndex(i);
      if (accountId != 0) {
        m_activeRegister = accountId;
        if (!m_registerViews.contains(accountId))
          m_registerViews.insert(accountId, RegisterView{});
        else
          m_registerViews[accountId].pending = true;
        if (auto *pageLayout = m_pages->widget(i)->layout())
          pageLayout->activate();
        applyRegisterView();
        scheduleRegisterView();
      }
      updateMoveActions();
      updateEditActions();
      setWindowTitle(QStringLiteral("zledger %1 — %2")
                         .arg(QLatin1String(kVersionString), m_sidebar->item(i)->text()));
      return;
    }
  }
}

void MainWindow::newAccount() {
  if (refuseReadOnly())
    return;
  AccountDialog dialog(this);
  if (dialog.exec() != QDialog::Accepted)
    return;
  Account a = dialog.account();
  a.sortOrder = 0;
  const auto id = m_db.addAccount(a);
  if (!id) {
    QMessageBox::warning(this, QStringLiteral("zledger"), m_db.lastError());
    return;
  }
  refresh();
  showAccount(*id);
}

void MainWindow::showAccountContextMenu(qint64 id, const QPoint &globalPos) {
  if (id == 0 || !m_db.account(id))
    return;
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("accountContextMenu"));
  auto *edit = menu.addAction(QStringLiteral("Edit Account…"));
  edit->setObjectName(QStringLiteral("contextEditAccountAction"));
  auto *remove = menu.addAction(QStringLiteral("Delete Account…"));
  remove->setObjectName(QStringLiteral("contextDeleteAccountAction"));
  QAction *chosen = menu.exec(globalPos);
  if (chosen == edit)
    editAccountById(id);
  else if (chosen == remove)
    deleteAccountById(id);
}

// Right-click menu for a register row. Like the account context menus, it
// selects the row under the cursor first. The opening-balance row is not an
// entry (double-clicking it does nothing), and empty space has no row, so
// neither shows a menu.
void MainWindow::showRegisterContextMenu(QTableWidget *table, const QPoint &pos) {
  if (!table || currentEntryTable() != table)
    return;
  QTableWidgetItem *item = nullptr;
  QPoint global = table->viewport()->mapToGlobal(pos);
  if (pos.x() < 0 || pos.y() < 0) {
    // Keyboard context menu (Menu key or Shift+F10): use the selected row.
    item = table->currentItem();
    if (item)
      global = table->viewport()->mapToGlobal(table->visualItemRect(item).center());
  } else {
    item = table->itemAt(pos);
  }
  if (!item)
    return;
  const int row = item->row();
  const auto *idItem = table->item(row, 0);
  if (!idItem)
    return;
  table->setCurrentCell(row, item->column());
  table->selectRow(row);
  updateEditActions();
  if (idItem->data(theme::kOpeningRole).toBool() || idItem->data(kEntryIdRole).toLongLong() == 0)
    return;
  const qint64 entryId = idItem->data(kEntryIdRole).toLongLong();

  QMenu menu(this);
  menu.setObjectName(QStringLiteral("registerContextMenu"));
  auto *edit = menu.addAction(QStringLiteral("Edit Entry…"));
  edit->setObjectName(QStringLiteral("registerEditEntry"));
  auto *remove = menu.addAction(QStringLiteral("Delete Entry…"));
  remove->setObjectName(QStringLiteral("registerDeleteEntry"));
  auto *duplicate = menu.addAction(QStringLiteral("Duplicate Entry"));
  duplicate->setObjectName(QStringLiteral("registerDuplicateEntry"));
  menu.addSeparator();
  auto *history = menu.addAction(QStringLiteral("History…"));
  history->setObjectName(QStringLiteral("registerHistory"));

  // Act on the entry the menu was opened for, if it is still shown.
  enum class Command { Edit, Delete, Duplicate, History };
  const qint64 accountId = selectedAccount();
  const QPointer<QTableWidget> guarded(table);
  bool handled = false;
  auto perform = [this, guarded, entryId, accountId, &handled, &menu](Command command) {
    if (handled)
      return;
    handled = true;
    menu.hide();
    QTableWidget *t = currentEntryTable();
    if (!guarded || t != guarded.data() || selectedAccount() != accountId)
      return;
    const int chosenRow = registerRow(t, entryId);
    if (chosenRow < 0)
      return;
    t->setCurrentCell(chosenRow, qMax(0, t->currentColumn()));
    t->selectRow(chosenRow);
    switch (command) {
    case Command::Edit:
      editEntry();
      break;
    case Command::Delete:
      deleteEntry();
      break;
    case Command::Duplicate:
      duplicateEntry();
      break;
    case Command::History:
      showEntryHistory();
      break;
    }
  };
  connect(edit, &QAction::triggered, &menu, [perform] { perform(Command::Edit); });
  connect(remove, &QAction::triggered, &menu, [perform] { perform(Command::Delete); });
  connect(duplicate, &QAction::triggered, &menu, [perform] { perform(Command::Duplicate); });
  connect(history, &QAction::triggered, &menu, [perform] { perform(Command::History); });
  menu.exec(global);
}

void MainWindow::editAccount() { editAccountById(selectedAccount()); }

void MainWindow::editAccountById(qint64 id) {
  if (refuseReadOnly())
    return;
  const auto account = m_db.account(id);
  if (!account)
    return;
  AccountDialog dialog(this);
  dialog.setAccount(*account);
  dialog.setTypeLocked(m_db.entryCount(id));
  if (dialog.exec() != QDialog::Accepted)
    return;
  Account updated = dialog.account();
  updated.id = id;
  if (!m_db.updateAccount(updated)) {
    QMessageBox::warning(this, QStringLiteral("zledger"), m_db.lastError());
    return;
  }
  const bool fromSummary = m_pages->currentIndex() == 0;
  refresh();
  showAccount(id);
  if (fromSummary) {
    m_sidebar->blockSignals(true);
    m_sidebar->setCurrentRow(0);
    m_sidebar->blockSignals(false);
    showSummary();
    for (int row = 0; row < m_summaryTable->rowCount(); ++row) {
      if (m_summaryTable->item(row, 0)->data(kAccountIdRole).toLongLong() == id) {
        m_summaryTable->setCurrentCell(row, 0);
        m_summaryTable->selectRow(row);
        break;
      }
    }
    updateMoveActions();
    updateEditActions();
  }
}

void MainWindow::deleteAccount() { deleteAccountById(selectedAccount()); }

void MainWindow::deleteAccountById(qint64 id) {
  if (refuseReadOnly())
    return;
  const auto account = m_db.account(id);
  if (!account)
    return;
  const int n = m_db.entryCount(id);
  if (n > 0) {
    QMessageBox::information(
        this, QStringLiteral("Delete Account"),
        n == 1 ? QStringLiteral("%1 has 1 entry. Delete its entries before deleting the account.").arg(account->name)
               : QStringLiteral("%1 has %2 entries. Delete its entries before deleting the account.")
                     .arg(account->name)
                     .arg(n));
    return;
  }
  const auto choice = QMessageBox::question(
      this, QStringLiteral("Delete Account"),
      QStringLiteral("Delete the account %1?").arg(account->name), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (choice != QMessageBox::Yes)
    return;
  if (!m_db.deleteAccount(id)) {
    QMessageBox::warning(this, QStringLiteral("zledger"), m_db.lastError());
    return;
  }
  if (m_activeRegister == id)
    m_activeRegister = 0;
  m_registerViews.remove(id);
  refresh();
  showSummary();
}

QTableWidget *MainWindow::currentEntryTable() const {
  QWidget *page = m_pages->currentWidget();
  if (!page || m_pages->currentIndex() == 0)
    return nullptr;
  if (auto *t = page->findChild<QTableWidget *>(QStringLiteral("bankEntries")))
    return t;
  if (auto *t = page->findChild<QTableWidget *>(QStringLiteral("creditCardEntries")))
    return t;
  return page->findChild<QTableWidget *>(QStringLiteral("brokerageEntries"));
}

qint64 MainWindow::selectedEntryId() const {
  QTableWidget *table = currentEntryTable();
  if (!table || table->currentRow() < 0 || !table->item(table->currentRow(), 0))
    return 0;
  return table->item(table->currentRow(), 0)->data(kEntryIdRole).toLongLong();
}

void MainWindow::newEntry() {
  if (refuseReadOnly())
    return;
  const qint64 id = selectedAccount();
  const auto account = m_db.account(id);
  if (!account || m_pages->currentIndex() == 0) {
    QMessageBox::information(this, QStringLiteral("New Entry"),
                             QStringLiteral("Open an account before adding an entry."));
    return;
  }
  if (usesBankEntries(account->type)) {
    BankEntryDialog dialog(id, true, [this](BankEntry &entry, QString *error) {
      const auto saved = m_db.addBankEntry(entry);
      if (!saved) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      entry.id = *saved;
      refresh();
      warnIfBeforeOpening(entry.accountId, entry.date);
      revealEntry(entry.accountId, entry.id);
      return true;
    }, this, isCreditCard(account->type));
    dialog.setOpeningDate(account->openingDate);
    dialog.exec();
  } else {
    BrokerageEntryDialog dialog(id, true, [this](BrokerageEntry &entry, QString *error) {
      const auto saved = m_db.addBrokerageEntry(entry);
      if (!saved) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      entry.id = *saved;
      refresh();
      warnIfBeforeOpening(entry.accountId, entry.date);
      revealEntry(entry.accountId, entry.id);
      return true;
    }, this);
    dialog.setOpeningDate(account->openingDate);
    connect(&dialog, &BrokerageEntryDialog::symbolEntered, this, &MainWindow::prefetchSymbol);
    dialog.exec();
    fetchSymbolsAsync(dialog.savedSymbols());
  }
  refresh();
  showAccount(id);
}

std::optional<BankEntry> findBankEntry(Database &db, qint64 accountId, qint64 entryId) {
  for (const auto &e : db.bankEntries(accountId))
    if (e.id == entryId)
      return e;
  return std::nullopt;
}

// Reconciled entries are protected: changing one needs a confirmation that
// names the risk.
bool confirmReconciledChange(QWidget *parent, const QString &action) {
  QMessageBox box(parent);
  box.setObjectName(QStringLiteral("reconciledConfirmDialog"));
  box.setIcon(QMessageBox::Warning);
  box.setWindowTitle(QStringLiteral("Reconciled Entry"));
  box.setText(QStringLiteral("This entry is reconciled."));
  box.setInformativeText(
      QStringLiteral("%1 a reconciled entry can make the account stop matching the statement it was "
                     "reconciled against, and a later reconcile may not balance.\n\n%1 it anyway?")
          .arg(action));
  auto *yes = box.addButton(QStringLiteral("%1 Anyway").arg(action), QMessageBox::AcceptRole);
  yes->setObjectName(QStringLiteral("reconciledConfirmYes"));
  auto *no = box.addButton(QMessageBox::Cancel);
  box.setDefaultButton(no);
  box.setEscapeButton(no);
  theme::apply(&box);
  box.exec();
  return box.clickedButton() == yes;
}

void MainWindow::editEntry() {
  if (refuseReadOnly())
    return;
  const qint64 accountId = selectedAccount();
  const auto account = m_db.account(accountId);
  const qint64 entryId = selectedEntryId();
  if (!account || entryId == 0)
    return;
  if (usesBankEntries(account->type)) {
    const auto found = findBankEntry(m_db, accountId, entryId);
    if (found && found->reconciled && !confirmReconciledChange(this, QStringLiteral("Edit")))
      return;
  }
  bool saved = false;
  if (usesBankEntries(account->type)) {
    BankEntry found;
    bool ok = false;
    for (const auto &e : m_db.bankEntries(accountId)) {
      if (e.id == entryId) {
        found = e;
        ok = true;
      }
    }
    if (!ok)
      return;
    BankEntryDialog dialog(accountId, false, [this, &saved](BankEntry &entry, QString *error) {
      if (!m_db.updateBankEntry(entry)) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      warnIfBeforeOpening(entry.accountId, entry.date);
      saved = true;
      return true;
    }, this, isCreditCard(account->type));
    dialog.setOpeningDate(account->openingDate);
    dialog.setEntry(found);
    dialog.exec();
  } else {
    BrokerageEntry found;
    QString previousSymbol;
    bool ok = false;
    for (const auto &e : m_db.brokerageEntries(accountId)) {
      if (e.id == entryId) {
        found = e;
        previousSymbol = e.symbol;
        ok = true;
      }
    }
    if (!ok)
      return;
    BrokerageEntryDialog dialog(accountId, false, [this, &saved](BrokerageEntry &entry, QString *error) {
      if (!m_db.updateBrokerageEntry(entry)) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      warnIfBeforeOpening(entry.accountId, entry.date);
      saved = true;
      return true;
    }, this);
    dialog.setEntry(found);
    dialog.setOpeningDate(account->openingDate);
    connect(&dialog, &BrokerageEntryDialog::symbolEntered, this, &MainWindow::prefetchSymbol);
    dialog.exec();
    QStringList symbols = dialog.savedSymbols();
    if (!previousSymbol.isEmpty() && !symbols.contains(previousSymbol))
      symbols << previousSymbol;
    fetchSymbolsAsync(symbols);
  }
  refresh();
  showAccount(accountId);
  if (saved)
    revealEntry(accountId, entryId);
}

// Opens the New Entry dialog prefilled from the selected entry, dated today.
// Nothing is saved until Save is pressed. Cleared and reconciled state is not
// copied, and neither is the bank transfer link, which pairs this entry with
// another account's entry. Brokerage entries copy their holding, shares,
// price, cost basis, fees, and cash override.
void MainWindow::duplicateEntry() {
  if (refuseReadOnly())
    return;
  const qint64 accountId = selectedAccount();
  const auto account = m_db.account(accountId);
  const qint64 entryId = selectedEntryId();
  if (!account || entryId == 0 || m_pages->currentIndex() == 0)
    return;
  if (usesBankEntries(account->type)) {
    auto found = findBankEntry(m_db, accountId, entryId);
    if (!found)
      return;
    BankEntry copy = *found;
    copy.id = 0;
    copy.date = QDate::currentDate();
    copy.cleared = false;
    copy.reconciled = false;
    copy.transferId.reset();
    BankEntryDialog dialog(accountId, true, [this](BankEntry &entry, QString *error) {
      const auto saved = m_db.addBankEntry(entry);
      if (!saved) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      entry.id = *saved;
      refresh();
      warnIfBeforeOpening(entry.accountId, entry.date);
      revealEntry(entry.accountId, entry.id);
      return true;
    }, this, isCreditCard(account->type));
    dialog.setOpeningDate(account->openingDate);
    dialog.setEntry(copy);
    dialog.exec();
  } else {
    std::optional<BrokerageEntry> found;
    for (const auto &e : m_db.brokerageEntries(accountId)) {
      if (e.id == entryId)
        found = e;
    }
    if (!found)
      return;
    BrokerageEntry copy = *found;
    copy.id = 0;
    copy.date = QDate::currentDate();
    BrokerageEntryDialog dialog(accountId, true, [this](BrokerageEntry &entry, QString *error) {
      const auto saved = m_db.addBrokerageEntry(entry);
      if (!saved) {
        if (error)
          *error = m_db.lastError();
        return false;
      }
      entry.id = *saved;
      refresh();
      warnIfBeforeOpening(entry.accountId, entry.date);
      revealEntry(entry.accountId, entry.id);
      return true;
    }, this);
    dialog.setOpeningDate(account->openingDate);
    dialog.setEntry(copy);
    connect(&dialog, &BrokerageEntryDialog::symbolEntered, this, &MainWindow::prefetchSymbol);
    dialog.exec();
    fetchSymbolsAsync(dialog.savedSymbols());
  }
  refresh();
  showAccount(accountId);
}

void MainWindow::deleteEntry() {
  if (refuseReadOnly())
    return;
  const qint64 accountId = selectedAccount();
  const auto account = m_db.account(accountId);
  const qint64 entryId = selectedEntryId();
  if (!account || entryId == 0)
    return;
  if (usesBankEntries(account->type)) {
    const auto found = findBankEntry(m_db, accountId, entryId);
    if (found && found->reconciled) {
      if (!confirmReconciledChange(this, QStringLiteral("Delete")))
        return;
    } else {
      const auto choice = QMessageBox::question(this, QStringLiteral("Delete Entry"),
                                                QStringLiteral("Delete the selected entry?"),
                                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
      if (choice != QMessageBox::Yes)
        return;
    }
  } else {
    const auto choice = QMessageBox::question(this, QStringLiteral("Delete Entry"),
                                              QStringLiteral("Delete the selected entry?"),
                                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (choice != QMessageBox::Yes)
      return;
  }
  const bool ok = usesBankEntries(account->type) ? m_db.deleteBankEntry(entryId)
                                                     : m_db.deleteBrokerageEntry(entryId);
  if (!ok)
    QMessageBox::warning(this, QStringLiteral("zledger"), m_db.lastError());
  refresh();
  showAccount(accountId);
}

void MainWindow::showEntryHistory() {
  const qint64 accountId = selectedAccount();
  const auto account = m_db.account(accountId);
  const qint64 entryId = selectedEntryId();
  if (!account || entryId == 0 || m_pages->currentIndex() == 0)
    return;
  zledger::showEntryHistory(this, m_db, usesBankEntries(account->type) ? EntryKind::Bank : EntryKind::Brokerage,
                            entryId);
}

void MainWindow::showDeletedEntries() {
  const qint64 accountId = selectedAccount();
  if (accountId == 0 || !m_db.account(accountId)) {
    QMessageBox::information(this, QStringLiteral("Deleted Entries"),
                             QStringLiteral("Select an account to see its deleted entries."));
    return;
  }
  zledger::showDeletedEntries(this, m_db, accountId);
}

void MainWindow::reconcileAccount() {
  if (refuseReadOnly())
    return;
  const qint64 id = selectedAccount();
  const auto account = m_db.account(id);
  if (!account) {
    QMessageBox::information(this, QStringLiteral("Reconcile"),
                             QStringLiteral("Select a bank or credit card account to reconcile."));
    return;
  }
  if (!usesBankEntries(account->type)) {
    QMessageBox::information(this, QStringLiteral("Reconcile"),
                             QStringLiteral("Reconcile is available for bank and credit card accounts only."));
    return;
  }
  const bool finished = runReconcileDialog(this, m_db, id);
  refresh();
  showAccount(id);
  if (finished) {
    const auto last = m_db.lastReconcile(id);
    if (last)
      statusBar()->showMessage(QStringLiteral("Reconciled %1 through %2.")
                                   .arg(account->name, last->statementDate.toString(Qt::ISODate)),
                               15000);
  }
}

void MainWindow::editHoldings() {
  if (refuseReadOnly())
    return;
  const qint64 id = selectedAccount();
  const auto account = m_db.account(id);
  if (!account || account->type != AccountType::Brokerage)
    return;
  HoldingsDialog dialog(m_db, id, this);
  dialog.exec();
  if (dialog.changed()) {
    refresh();
    showAccount(id);
  }
}

void MainWindow::finishRefreshSummary() {
  m_refreshSummaryPending = false;
  QString text = QuoteService::refreshSummaryText(m_refreshUpdated, m_quotes.manualHoldingCount(), m_refreshFailed);
  if (!m_refreshErrors.isEmpty())
    text += QStringLiteral(" (%1)").arg(m_refreshErrors.join(QStringLiteral(", ")));
  statusBar()->showMessage(text, 15000);
}

void MainWindow::showReconcileHistory() {
  const qint64 id = selectedAccount();
  const auto account = m_db.account(id);
  if (!account) {
    QMessageBox::information(this, QStringLiteral("Reconcile History"),
                             QStringLiteral("Select a bank or credit card account to see its reconcile history."));
    return;
  }
  if (!usesBankEntries(account->type)) {
    QMessageBox::information(this, QStringLiteral("Reconcile History"),
                             QStringLiteral("Reconcile history is available for bank and credit card accounts only."));
    return;
  }
  zledger::showReconcileHistory(this, m_db, id);
}

void MainWindow::fetchSymbolsAsync(const QStringList &symbols) {
  for (const QString &symbol : symbols) {
    const QString normalized = normalizeSymbol(symbol);
    if (m_quotes.isManualTicker(normalized))
      continue; // manual-price holdings are never requested
    if (!normalized.isEmpty() && !m_fetchQueue.contains(normalized))
      m_fetchQueue << normalized;
  }
  startNextFetch();
}

void MainWindow::prefetchSymbol(const QString &symbol) {
  const QString normalized = normalizeSymbol(symbol);
  if (normalized.isEmpty())
    return;
  if (m_fetchQueue.contains(normalized))
    return;
  const auto *running = static_cast<QuoteFetchThread *>(m_fetchThread);
  if (running && running->symbol() == normalized)
    return;
  const ResolvedPrice cached = m_quotes.currentPrice(normalized, QDateTime::currentDateTimeUtc());
  if (cached.hasPrice() && cached.source == ResolvedPrice::Source::Live && !cached.stale)
    return;
  fetchSymbolsAsync({normalized});
}

void MainWindow::startNextFetch() {
  if (m_fetchRunning || m_fetchQueue.isEmpty())
    return;
  while (!m_fetchQueue.isEmpty() && m_quotes.isManualTicker(m_fetchQueue.first()))
    m_fetchQueue.removeFirst();
  if (m_fetchQueue.isEmpty()) {
    if (m_refreshSummaryPending)
      finishRefreshSummary();
    emit quoteFetchFinished();
    return;
  }
  const QString symbol = m_fetchQueue.takeFirst();
  m_fetchRunning = true;
  auto *thread = new QuoteFetchThread(m_quotes.provider(), symbol, this);
  m_fetchThread = thread;
  connect(thread, &QThread::finished, this, [this, thread] {
    if (thread->quote) {
      if (m_quotes.storeQuote(*thread->quote, QDateTime::currentDateTimeUtc())) {
        ++m_refreshUpdated;
      } else {
        ++m_refreshFailed;
        m_refreshErrors << thread->symbol();
        m_quotes.recordRefreshFailure(thread->symbol(), QStringLiteral("the quote could not be stored"));
      }
    } else {
      ++m_refreshFailed;
      m_refreshErrors << thread->symbol();
      m_quotes.recordRefreshFailure(thread->symbol(), thread->error);
    }
    if (m_fetchThread == thread)
      m_fetchThread = nullptr;
    thread->deleteLater();
    m_fetchRunning = false;
    refresh();
    if (m_fetchQueue.isEmpty()) {
      if (m_refreshSummaryPending)
        finishRefreshSummary();
      emit quoteFetchFinished();
    }
    else
      startNextFetch();
  });
  thread->start();
}

void MainWindow::setServerBanner(const QString &text) {
  if (!m_serverBanner)
    return;
  m_serverBanner->setText(text);
  m_serverBanner->setVisible(!text.isEmpty());
}

void MainWindow::setReadOnlyMode(bool readOnly) { m_readOnlyMode = readOnly; }

bool MainWindow::refuseReadOnly() {
  if (!m_readOnlyMode)
    return false;
  QMessageBox::information(this, QStringLiteral("Read-only offline copy"),
                           QStringLiteral("This is a read-only offline copy. Changes can be made when the server is reachable."));
  return true;
}

} // namespace zledger
