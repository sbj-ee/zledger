#pragma once

#include "Auth.hpp"
#include "Database.hpp"

#include <QDateTime>
#include <QObject>

#include <functional>

class QTimer;

namespace zledger { class BackupScheduler; }

namespace zledger {

class MainWindow;
class QuoteService;
class QuoteProvider;
class ActivityFilter;
class ServerSession;

// Owns the sign-in gate: nothing from the ledger is shown until the single
// user has signed in. Lock (explicit or idle timeout) hides the main window
// and asks again.
class AppController : public QObject {
  Q_OBJECT
public:
  AppController(Database &db, QuoteProvider &provider, QObject *parent = nullptr);
  ~AppController() override;

  // First-run setup if needed, then sign-in. Returns false if the user quit.
  bool start();
  void lock();

  MainWindow *mainWindow() const { return m_window; }
  Session &session() { return m_session; }
  AuthManager &auth() { return m_auth; }

  void setClockForTests(std::function<QDateTime()> clock) { m_clock = std::move(clock); }
  QTimer *idleTimerForTests() const { return m_idleTimer; }

  BackupScheduler &backups();
  // Backup on close, while the ledger is still open. Does nothing if locked.
  void backupOnClose();

private:
  bool promptSignIn();
  bool startServerMode();
  void showMain();
  QDateTime now() const;
  void updateIdle();
  void recordActivity();

  Database &m_db;
  QuoteProvider &m_provider;
  AuthManager m_auth;
  Session m_session;
  MainWindow *m_window = nullptr;
  QuoteService *m_quotes = nullptr;
  QTimer *m_idleTimer = nullptr;
  ActivityFilter *m_filter = nullptr;
  BackupScheduler *m_backups = nullptr;
  std::function<QDateTime()> m_clock;
  ServerSession *m_server = nullptr;
  QTimer *m_serverTimer = nullptr;
};

} // namespace zledger
