#include "AppController.hpp"

#include "AuthDialogs.hpp"
#include "MainWindow.hpp"
#include "QuoteService.hpp"

#include <QApplication>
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
  bool ok = false;
  const int idle = m_db.setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("15")).toInt(&ok);
  m_session.setIdleTimeoutMinutes(ok && idle >= 0 ? idle : 15);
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
    const qint64 remaining =
        m_session.idleTimeoutMinutes() > 0
            ? qint64(m_session.idleTimeoutMinutes()) * 60 * 1000 - m_session.lastActivity().msecsTo(time)
            : -1;
    if (remaining >= 0)
      m_window->setIdleCountdown(remaining);
    else
      m_window->clearIdleCountdown();
  }
}

AppController::~AppController() {
  delete m_window;
  delete m_quotes;
}

bool AppController::start() {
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

bool AppController::promptSignIn() {
  LoginDialog login(m_auth);
  const bool accepted = login.exec() == QDialog::Accepted;
  if (!accepted && m_db.isEncrypted())
    m_db.close();
  return accepted;
}

void AppController::showMain() {
  m_session.unlock(now());
  bool ok = false;
  const int idle = m_db.setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("15")).toInt(&ok);
  m_session.setIdleTimeoutMinutes(ok && idle >= 0 ? idle : 15);
  if (!m_window) {
    auto *quotes = new QuoteService(m_db, m_provider);
    m_window = new MainWindow(m_db, *quotes);
    m_quotes = quotes;
    connect(m_window, &MainWindow::lockRequested, this, &AppController::lock, Qt::QueuedConnection);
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
