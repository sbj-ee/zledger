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
  explicit ActivityFilter(Session *session, QObject *parent = nullptr) : QObject(parent), m_session(session) {}

protected:
  bool eventFilter(QObject *watched, QEvent *event) override {
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::Wheel:
      m_session->noteActivity(QDateTime::currentDateTimeUtc());
      break;
    default:
      break;
    }
    return QObject::eventFilter(watched, event);
  }

private:
  Session *m_session;
};

AppController::AppController(Database &db, QuoteProvider &provider, QObject *parent)
    : QObject(parent), m_db(db), m_provider(provider), m_auth(db) {
  bool ok = false;
  const int idle = m_db.setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("15")).toInt(&ok);
  m_session.setIdleTimeoutMinutes(ok && idle >= 0 ? idle : 15);
  m_idleTimer = new QTimer(this);
  m_idleTimer->setInterval(5000);
  connect(m_idleTimer, &QTimer::timeout, this, [this] {
    if (m_session.isUnlocked() && !m_session.checkIdle(QDateTime::currentDateTimeUtc()))
      lock();
  });
  m_filter = new ActivityFilter(&m_session, this);
  qApp->installEventFilter(m_filter);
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
  m_session.unlock(QDateTime::currentDateTimeUtc());
  bool ok = false;
  const int idle = m_db.setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("15")).toInt(&ok);
  m_session.setIdleTimeoutMinutes(ok && idle >= 0 ? idle : 15);
  if (!m_window) {
    auto *quotes = new QuoteService(m_db, m_provider);
    m_window = new MainWindow(m_db, *quotes);
    m_quotes = quotes;
    connect(m_window, &MainWindow::lockRequested, this, &AppController::lock, Qt::QueuedConnection);
  } else {
    m_window->refresh();
  }
  m_window->show();
  m_idleTimer->start();
}

void AppController::lock() {
  m_session.lock();
  m_idleTimer->stop();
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
