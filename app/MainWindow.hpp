#pragma once

#include "Database.hpp"
#include "QuoteService.hpp"
#include "Theme.hpp"
#include "Valuation.hpp"

#include <QMainWindow>
#include <QStringList>

class QAction;
class QLabel;
class QListWidget;
class QStackedWidget;
class QTableWidget;
class QThread;

namespace zledger { class BackupScheduler; }

namespace zledger { class Updater; }

namespace zledger {

// One window: a read-only Summary page (the main screen) and one page per
// account, reached from the sidebar. Accounts and entries are edited from
// the Account and Entry menus and the toolbar.
class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  MainWindow(Database &db, QuoteService &quotes, QWidget *parent = nullptr);
  ~MainWindow() override;

  void refresh();
  void showSummary();
  void showAccount(qint64 accountId);

  // Idle-lock countdown driven by AppController's activity filter and timer.
  void setIdleCountdown(qint64 remainingMs);
  void clearIdleCountdown();

  // Exposed for GUI tests.
  QStackedWidget *pages() const { return m_pages; }
  QTableWidget *summaryTable() const { return m_summaryTable; }
  QLabel *summaryTotal() const { return m_total; }
  QLabel *summaryQuoteLine() const { return m_quoteStatus; }
  QListWidget *sidebar() const { return m_sidebar; }
  QLabel *emptyHint() const { return m_emptyHint; }

  void showSettings();
  void backUpNow();
  void restoreFromBackup();
  void setBackupScheduler(BackupScheduler *b) { m_backups = b; }

  void newAccount();
  void editAccount();
  void deleteAccount();
  void newEntry();
  void editEntry();
  void deleteEntry();
  void reconcileAccount();
  void showReconcileHistory();

  // Fetches quotes for symbols on a worker thread. Results are stored on the
  // UI thread through the quote cache. Failures keep the cached price.
  void fetchSymbolsAsync(const QStringList &symbols);
  // Fetch unless a fresh quote is cached or the symbol is already being fetched.
  void prefetchSymbol(const QString &symbol);
  bool quoteFetchRunning() const { return m_fetchRunning; }

signals:
  void lockRequested();
  void stayUnlockedRequested();
  void idleLockSettingChanged(int minutes);
  void quoteFetchFinished();
  void ledgerRestored();

private:
  void moveSelected(int direction);
  void editAccountById(qint64 id);
  void deleteAccountById(qint64 id);
  void showAccountContextMenu(qint64 id, const QPoint &globalPos);
  qint64 selectedAccount() const;
  void updateMoveActions();
  void updateEditActions();
  QWidget *buildSummaryPage();
  QWidget *buildAccountPage(const Account &a);
  QTableWidget *currentEntryTable() const;
  qint64 selectedEntryId() const;
  void startNextFetch();
  void warnIfBeforeOpening(qint64 accountId, QDate date);
  void changeFontSize(int size);
  void updateQuoteStatus();

  Database &m_db;
  QuoteService &m_quotes;
  QListWidget *m_sidebar = nullptr;
  QStackedWidget *m_pages = nullptr;
  QTableWidget *m_summaryTable = nullptr;
  QLabel *m_total = nullptr;
  QLabel *m_quoteStatus = nullptr;
  QLabel *m_emptyHint = nullptr;
  QAction *m_moveUp = nullptr;
  QAction *m_moveDown = nullptr;
  QAction *m_editAccount = nullptr;
  QAction *m_deleteAccount = nullptr;
  QAction *m_newEntry = nullptr;
  QAction *m_editEntry = nullptr;
  QAction *m_deleteEntry = nullptr;
  QAction *m_reconcile = nullptr;
  QAction *m_reconcileHistory = nullptr;
  Summary m_summarySnapshot;
  bool m_loading = false;
  bool m_fetchRunning = false;
  QStringList m_fetchQueue;
  QThread *m_fetchThread = nullptr;
  Updater *m_updater = nullptr;
  QLabel *m_idleCountdown = nullptr;
  QWidget *m_idleNotice = nullptr;
  QLabel *m_idleNoticeLabel = nullptr;
  BackupScheduler *m_backups = nullptr;
};

} // namespace zledger
