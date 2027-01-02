#include "AppController.hpp"

#include "AuthDialogs.hpp"
#include "Backup.hpp"
#include "MainWindow.hpp"
#include "QuoteService.hpp"
#include "ServerMode.hpp"

#include <QInputDialog>
#include <QLineEdit>

#include <QApplication>
#include <QPointer>
#include <QEvent>
#include <QMessageBox>
#include <QTimer>

namespace zledger {

// Records user activity (keys, mouse, wheel) for the idle timeout.
class ActivityFilter : public QObject {
public:
  ActivityFilter(std::function<void()> activity, QObject *parent = nullptr)
      : QObject(parent), m_activity(std::move(activity)) {}

protected:
  bool eventFilter(QObject *watched, QEvent *event) override {
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::Wheel:
      m_activity();
      break;
    default:
      break;
    }
    return QObject::eventFilter(watched, event);
  }

private:
  std::function<void()> m_activity;
};

AppController::AppController(Database &db, QuoteProvider &provider, QObject *parent)
    : QObject(parent), m_db(db), m_provider(provider), m_auth(db) {
  m_session.setIdleTimeoutMinutes(Session::loadIdleTimeout(m_db));
  // One timer both enforces the idle lock and updates its countdown.
  m_idleTimer = new QTimer(this);
  m_idleTimer->setObjectName(QStringLiteral("idleLockTimer"));
  m_idleTimer->setInterval(1000);
  m_idleTimer->setTimerType(Qt::PreciseTimer);
  connect(m_idleTimer, &QTimer::timeout, this, &AppController::updateIdle);
  m_filter = new ActivityFilter([this] { recordActivity(); }, this);
  qApp->installEventFilter(m_filter);
}

QDateTime AppController::now() const {
  return m_clock ? m_clock() : QDateTime::currentDateTimeUtc();
}

void AppController::recordActivity() {
  if (!m_session.isUnlocked())
    return;
  m_session.noteActivity(now());
  if (!m_window)
    return;
  const qint64 remaining = qint64(m_session.idleTimeoutMinutes()) * 60 * 1000;
  m_window->setIdleCountdown(remaining);
}

void AppController::updateIdle() {
  if (!m_session.isUnlocked()) {
    if (m_window)
      m_window->clearIdleCountdown();
    return;
  }
  const QDateTime time = now();
  if (!m_session.checkIdle(time)) {
    lock();
    return;
  }
  if (m_window) {
    m_window->setIdleCountdown(qint64(m_session.idleTimeoutMinutes()) * 60 * 1000 -
                               m_session.lastActivity().msecsTo(time));
  }
}

BackupScheduler &AppController::backups() {
  if (!m_backups) {
    m_backups = new BackupScheduler(m_db, this);
    if (m_clock)
      m_backups->setClockForTests(m_clock);
  }
  return *m_backups;
}

void AppController::backupOnClose() {
  if (backups().canBackUp())
    backups().backupBeforeClose();
}

AppController::~AppController() {
  delete m_window;
  delete m_quotes;
}

bool AppController::start() {
  if (ServerConfig::load().configured())
    return startServerMode();
  if (!m_auth.isSetUp()) {
    SetupDialog setup(m_auth);
    if (setup.exec() != QDialog::Accepted)
      return false;
  }
  if (!promptSignIn())
    return false;
  showMain();
  return true;
}

bool AppController::startServerMode() {
  const ServerConfig config = ServerConfig::load();
  for (int attempt = 0; attempt < 3; ++attempt) {
    bool ok = false;
    const QString password = QInputDialog::getText(nullptr, QStringLiteral("zledger"),
                                                   QStringLiteral("Ledger password for the server:"), QLineEdit::Password,
                                                   QString(), &ok);
    if (!ok)
      return false;
    delete m_server;
    m_server = new ServerSession(m_db, config, this);
    for (const auto &h : m_serverExtraHeaders)
      m_server->client().setExtraHeader(h.first, h.second);
    QString message;
    const ServerSession::Start result = m_server->start(password, &message);
    if (result == ServerSession::Start::Failed) {
      QMessageBox::warning(nullptr, QStringLiteral("zledger"), message);
      continue;
    }
    QPointer<ServerSession> serverGuard(m_server);
    backups().setRemoteBackupProvider([serverGuard](QByteArray &bytes, QString *error, bool automatic) {
      if (!serverGuard) {
        if (error)
          *error = QStringLiteral("The server session is not open. Sign in and try again.");
        return false;
      }
      return serverGuard->downloadBackup(bytes, error, automatic);
    });
    showMain();
    m_window->setReadOnlyMode(result == ServerSession::Start::OfflineCache);
    m_window->setServerBanner(m_server->bannerText());
    connect(m_server, &ServerSession::bannerChanged, m_window, &MainWindow::setServerBanner);
    connect(m_server, &ServerSession::ledgerChanged, this, [this] {
      if (m_window && !QApplication::activeModalWidget())
        m_window->refresh();
    });
    connect(m_server, &ServerSession::conflict, this, [this](const QString &text) {
      QMessageBox::warning(m_window, QStringLiteral("Changed on another device"), text);
    });
    connect(m_server, &ServerSession::readOnlyChanged, this, [this](bool readOnly) {
      if (m_window)
        m_window->setReadOnlyMode(readOnly);
    });
    // Deferred long-poll reloads (while a dialog was open) are applied once
    // the dialog closes. This timer never sends changes.
    m_serverTimer = new QTimer(this);
    m_serverTimer->setInterval(500);
    connect(m_serverTimer, &QTimer::timeout, this, [this] {
      if (m_server)
        m_server->applyPendingReload();
    });
    m_serverTimer->start();
    return true;
  }
  return false;
}

bool AppController::promptSignIn() {
  LoginDialog login(m_auth);
  const bool accepted = login.exec() == QDialog::Accepted;
  if (!accepted && m_db.isEncrypted())
    m_db.close();
  return accepted;
}

void AppController::showMain() {
  m_session.unlock(now());
  m_session.setIdleTimeoutMinutes(Session::loadIdleTimeout(m_db));
  if (!m_window) {
    auto *quotes = new QuoteService(m_db, m_provider);
    m_window = new MainWindow(m_db, *quotes);
    m_window->setBackupScheduler(&backups());
    m_quotes = quotes;
    connect(m_window, &MainWindow::lockRequested, this, &AppController::lock, Qt::QueuedConnection);
    connect(m_window, &MainWindow::idleLockSettingChanged, this, [this](int minutes) {
      if (!m_session.isUnlocked())
        return;
      m_session.setIdleTimeoutMinutes(Session::isValidIdleTimeout(minutes) ? minutes
                                                                         : Session::kDefaultIdleMinutes);
      updateIdle();
    });
    connect(m_window, &MainWindow::stayUnlockedRequested, this, [this] {
      if (!m_session.isUnlocked())
        return;
      recordActivity();
    });
  } else {
    m_window->refresh();
  }
  updateIdle();
  m_window->show();
  m_idleTimer->start();
  // Daily backup: on launch (after sign-in) and hourly while running.
  m_backups->start();
}

void AppController::lock() {
  m_session.lock();
  m_idleTimer->stop();
  if (m_window)
    m_window->clearIdleCountdown();
  // Destroy the window so its widgets no longer hold ledger data.
  const bool quitOnLast = QApplication::quitOnLastWindowClosed();
  QApplication::setQuitOnLastWindowClosed(false);
  if (m_window)
    m_window->hide();
  delete m_window;
  m_window = nullptr;
  delete m_quotes;
  m_quotes = nullptr;

  // Idle lock: back up while the ledger is still open, so that quitting from
  // the lock screen (idle lock, then quit) leaves a fresh backup.
  backupOnClose();
  if (m_db.isEncrypted()) {
    while (!m_db.save(true)) {
      const auto choice = QMessageBox::critical(
          nullptr, QStringLiteral("zledger"),
          QStringLiteral("Could not save the encrypted ledger:\n%1").arg(m_db.lastError()),
          QMessageBox::Retry | QMessageBox::Discard, QMessageBox::Retry);
      if (choice == QMessageBox::Discard)
        break;
    }
    m_db.close();
  }
  QApplication::setQuitOnLastWindowClosed(quitOnLast);
  if (promptSignIn()) {
    showMain();
  } else {
    qApp->quit();
  }
}

} // namespace zledger
