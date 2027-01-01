#pragma once

#include "Database.hpp"
#include "QuoteService.hpp"
#include "Theme.hpp"
#include "Valuation.hpp"

#include <QHash>
#include <QMainWindow>
#include <QStringList>
#include <QUrl>

#include <functional>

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
  // Server mode: banner text (empty hides it) and read-only offline view.
  void setServerBanner(const QString &text);
  void setReadOnlyMode(bool readOnly);
  bool readOnlyMode() const { return m_readOnlyMode; }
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
  void setBackupScheduler(BackupScheduler *b);
  // Tests replace this so that Open Folder never launches a file manager.
  void setBackupFolderOpener(std::function<bool(const QUrl &)> opener) { m_backupFolderOpener = std::move(opener); }

  void newAccount();
  void editAccount();
  void deleteAccount();
  void newEntry();
  void editEntry();
  void deleteEntry();
  void reconcileAccount();
  void showReconcileHistory();
  void showEntryHistory();
  void showDeletedEntries();
  void editHoldings();

  // Fetches quotes for symbols on a worker thread. Results are stored on the
  // UI thread through the quote cache. Failures keep the cached price.
  void fetchSymbolsAsync(const QStringList &symbols);
  // Fetch unless a fresh quote is cached or the symbol is already being fetched.
  void prefetchSymbol(const QString &symbol);
  bool quoteFetchRunning() const { return m_fetchRunning; }

protected:
  void showEvent(QShowEvent *event) override;


signals:
  void serverSettingsChanged();
  void lockRequested();
  void stayUnlockedRequested();
  void idleLockSettingChanged(int minutes);
  void quoteFetchFinished();
  void ledgerRestored();

private:
  // Session-only register position, keyed by account. Never written to disk.
  struct RegisterView {
    enum class Mode { Newest, Oldest, Entry, Restore };
    Mode mode = Mode::Newest;
    bool pending = true;
    int vertical = 0;
    int horizontal = 0;
    qint64 entryId = 0; // current entry, or the entry to reveal
    int column = 0;
    bool opening = false; // current row is the opening balance
    bool selected = false;
    bool atBottom = false;
  };
  void saveRegisterView();
  void applyRegisterView();
  void scheduleRegisterView();
  void revealEntry(qint64 accountId, qint64 entryId);
  void jumpRegister(bool newest);

  void moveSelected(int direction);
  void editAccountById(qint64 id);
  void deleteAccountById(qint64 id);
  void showAccountContextMenu(qint64 id, const QPoint &globalPos);
  void showRegisterContextMenu(QTableWidget *table, const QPoint &pos);
  void duplicateEntry();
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
  void finishRefreshSummary();
  void updateBackupStatus();

  QHash<qint64, RegisterView> m_registerViews;
  qint64 m_activeRegister = 0;
  quint64 m_registerGeneration = 0;

  Database &m_db;
  QLabel *m_serverBanner = nullptr;
  bool m_readOnlyMode = false;
  bool refuseReadOnly();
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
  QAction *m_holdings = nullptr;
  QAction *m_entryHistory = nullptr;
  QAction *m_deletedEntries = nullptr;
  QAction *m_oldestEntry = nullptr;
  QAction *m_newestEntry = nullptr;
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
  QMetaObject::Connection m_backupConnection;
  QMetaObject::Connection m_backupDestroyed;
  QLabel *m_lastBackup = nullptr;
  QLabel *m_backupWarning = nullptr;
  bool m_manualBackup = false;
  std::function<bool(const QUrl &)> m_backupFolderOpener;
  bool m_refreshSummaryPending = false;
  int m_refreshUpdated = 0;
  int m_refreshFailed = 0;
  QStringList m_refreshErrors;
};

} // namespace zledger
