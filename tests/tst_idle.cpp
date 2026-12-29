#include "AppController.hpp"
#include "Backup.hpp"
#include "AuthDialogs.hpp"
#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "MainWindow.hpp"
#include "Theme.hpp"
#include "Updater.hpp"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPointer>
#include <QPushButton>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTimeZone>
#include <QtTest>

#include <sodium.h>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic-test-password");

// Exercises the real controller, including its sign-in and lock dialogs.
class Fixture {
public:
  Fixture() {
    path = dir.filePath(QStringLiteral("ledger.sqlite"));
    clock = QDateTime(QDate(2027, 1, 1), QTime(12, 0), QTimeZone::utc());
    db = std::make_unique<Database>();
    db->attachEncryptedPath(path);
    controller = newController();
    driver.setInterval(5);
    QObject::connect(&driver, &QTimer::timeout, &driver, [this] {
      for (QWidget *w : QApplication::topLevelWidgets()) {
        auto *login = qobject_cast<LoginDialog *>(w);
        if (!login || !login->isVisible() || login->property("testHandled").toBool())
          continue;
        login->setProperty("testHandled", true);
        ++loginCount;
        if (loginCount > 1) {
          lockedWindowGone = controller->mainWindow() == nullptr;
          lockedTimerStopped = !controller->idleTimerForTests()->isActive();
          for (QWidget *top : QApplication::topLevelWidgets()) {
            if (!top->isVisible())
              continue;
            for (const char *name : {"idleLockCountdown", "idleLockNotice"}) {
              auto *child = top->findChild<QWidget *>(QLatin1String(name));
              if (child && child->isVisible())
                countdownVisibleWhileLocked = true;
            }
          }
        }
        if (manualLogin)
          continue;
        signIn(login);
      }
    });
    driver.start();
  }

  ~Fixture() { controller.reset(); }

  std::unique_ptr<AppController> newController() {
    auto c = std::make_unique<AppController>(*db, provider);
    c->setClockForTests([this] { return clock; });
    const QString home = dir.filePath(QStringLiteral("home"));
#ifdef Q_OS_MACOS
    QDir().mkpath(home + QStringLiteral("/Library/CloudStorage/Box-Box"));
#endif
    c->backups().setHomeForTests(home);
    return c;
  }

  bool create(const QString &storedSetting = QString()) {
    db->attachEncryptedPath(path);
    AuthManager auth(*db);
    if (!auth.setUp(kPassword))
      return false;
    if (!storedSetting.isNull()) {
      if (!db->unlockEncrypted(path, kPassword))
        return false;
      const bool ok = db->setSetting(QStringLiteral("idle_lock_minutes"), storedSetting);
      db->close();
      return ok;
    }
    return true;
  }

  void signIn(LoginDialog *login) {
    login->findChild<QLineEdit *>(QStringLiteral("loginPassword"))->setText(kPassword);
    login->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
  }

  MainWindow *window() const { return controller->mainWindow(); }
  QLabel *countdown() const { return window()->findChild<QLabel *>(QStringLiteral("idleLockCountdown")); }
  QWidget *notice() const { return window()->findChild<QWidget *>(QStringLiteral("idleLockNotice")); }
  QString noticeText() const {
    return window()->findChild<QLabel *>(QStringLiteral("idleLockNoticeLabel"))->text();
  }
  QPushButton *stay() const {
    return window()->findChild<QPushButton *>(QStringLiteral("stayUnlockedButton"));
  }

  void tick() {
    QTimer *timer = controller->idleTimerForTests();
    QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
  }
  void advance(qint64 seconds) {
    clock = clock.addSecs(seconds);
    tick();
  }

  void reopen() {
    controller.reset();
    db->close();
    db = std::make_unique<Database>();
    db->attachEncryptedPath(path);
    controller = newController();
    loginCount = 0;
  }

  QTemporaryDir dir;
  QString path;
  QDateTime clock;
  FakeQuoteProvider provider;
  std::unique_ptr<Database> db;
  std::unique_ptr<AppController> controller;
  QTimer driver;
  int loginCount = 0;
  bool manualLogin = false;
  bool lockedWindowGone = false;
  bool lockedTimerStopped = false;
  bool countdownVisibleWhileLocked = false;
};

void screenshot(QWidget *widget, const QString &name) {
  const QString dir = qEnvironmentVariable("ZLEDGER_SCREENSHOT_DIR");
  if (dir.isEmpty())
    return;
  QApplication::processEvents();
  QVERIFY(widget->grab().save(QDir(dir).filePath(name)));
}
} // namespace

class TstIdle : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    QVERIFY(sodium_init() >= 0);
    theme::apply(*qApp);
    Updater::setCheckAtStartupEnabled(false);
  }

  void countdownAndNoticeFollowIdleTimer() {
    Fixture f;
    QVERIFY(f.create());
    QVERIFY(f.controller->start());
    MainWindow *w = f.window();
    QVERIFY(w);
    QApplication::processEvents();

    QVERIFY(f.countdown()->isVisible());
    QVERIFY(w->statusBar()->isAncestorOf(f.countdown()));
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    w->statusBar()->showMessage(QStringLiteral("Temporary message"));
    QVERIFY(f.countdown()->isVisible());
    w->statusBar()->clearMessage();
    QCOMPARE(f.controller->idleTimerForTests()->interval(), 1000);

    f.advance(3 * 60);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 12 min"));
    QVERIFY(!f.notice()->isVisible());
    w->resize(1100, 650);
    screenshot(w, QStringLiteral("status-bar.png"));

    f.advance(11 * 60);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 1 min"));
    QVERIFY(f.notice()->isVisible());
    QCOMPARE(f.noticeText(), QStringLiteral("Locking in 60 s"));

    f.advance(1);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 59 s"));
    QCOMPARE(f.noticeText(), QStringLiteral("Locking in 59 s"));
    QVERIFY(!f.notice()->isWindow());
    QVERIFY(!qobject_cast<QDialog *>(f.notice()));
    QCOMPARE(f.notice()->windowModality(), Qt::NonModal);
    QVERIFY(QApplication::activeModalWidget() == nullptr);
    QVERIFY(w->isEnabled());

    // Every activity type that resets the idle lock also resets both displays.
    QTest::keyClick(w, Qt::Key_A);
    QCOMPARE(f.controller->session().lastActivity(), f.clock);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    QVERIFY(!f.notice()->isVisible());

    for (int kind = 0; kind < 3; ++kind) {
      f.advance(14 * 60 + 15);
      QVERIFY(f.notice()->isVisible());
      const QPointF pos(5, 5);
      const QPointF global = w->mapToGlobal(QPoint(5, 5));
      if (kind == 0) {
        QMouseEvent e(QEvent::MouseMove, pos, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(w, &e);
      } else if (kind == 1) {
        QMouseEvent e(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(w->statusBar(), &e);
      } else {
        QWheelEvent e(pos, global, QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
        QApplication::sendEvent(w, &e);
      }
      QCOMPARE(f.controller->session().lastActivity(), f.clock);
      QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
      QVERIFY(!f.notice()->isVisible());
    }

    // An event that is not user activity does not reset the timer.
    f.advance(14 * 60);
    const QDateTime before = f.controller->session().lastActivity();
    QEvent update(QEvent::UpdateRequest);
    QApplication::sendEvent(w, &update);
    QCOMPARE(f.controller->session().lastActivity(), before);
    QVERIFY(f.notice()->isVisible());
    screenshot(w, QStringLiteral("idle-lock-notice.png"));

    // Use an actual click, including mouse press and release.
    QTest::mouseClick(f.stay(), Qt::LeftButton);
    QCOMPARE(f.controller->session().lastActivity(), f.clock);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    QVERIFY(!f.notice()->isVisible());

    f.advance(15 * 60 - 1);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 1 s"));
    QVERIFY(f.controller->session().isUnlocked());

    // The button itself resets the timer, independently of the event filter.
    f.stay()->click();
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    QVERIFY(!f.notice()->isVisible());

    f.advance(15 * 60);
    QCOMPARE(f.loginCount, 2);
    QVERIFY(f.lockedWindowGone);
    QVERIFY(f.lockedTimerStopped);
    QVERIFY(!f.countdownVisibleWhileLocked);
    // The fixture signed back in after the lock.
    QVERIFY(f.controller->session().isUnlocked());
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    QVERIFY(!f.notice()->isVisible());

    f.advance(14 * 60);
    QVERIFY(f.notice()->isVisible());
    f.controller->lock();
    QCOMPARE(f.loginCount, 3);
    QVERIFY(f.lockedWindowGone);
    QVERIFY(!f.countdownVisibleWhileLocked);
  }

  void idleChoicesPersistAcrossReopen_data() {
    QTest::addColumn<int>("minutes");
    QTest::newRow("5 minutes") << 5;
    QTest::newRow("15 minutes") << 15;
    QTest::newRow("30 minutes") << 30;
    QTest::newRow("60 minutes") << 60;
  }

  void idleChoicesPersistAcrossReopen() {
    QFETCH(int, minutes);
    Fixture f;
    // Start with a different stored value so that saving is observable.
    QVERIFY(f.create(minutes == 30 ? QStringLiteral("60") : QStringLiteral("30")));
    QVERIFY(f.controller->start());

    auto *action = f.window()->findChild<QAction *>(QStringLiteral("settingsAction"));
    QVERIFY(action);
    QCOMPARE(action->menuRole(), QAction::PreferencesRole);
    bool inAccountMenu = false;
    for (QAction *top : f.window()->menuBar()->actions()) {
      if (top->text() == QStringLiteral("&Account") && top->menu())
        inAccountMenu = top->menu()->actions().contains(action);
    }
    QVERIFY(inAccountMenu);
    action->trigger();

    auto *dialog = f.window()->findChild<QDialog *>(QStringLiteral("settingsDialog"));
    QVERIFY(dialog);
    QVERIFY(dialog->isVisible());
    auto *security = dialog->findChild<QGroupBox *>(QStringLiteral("securitySettings"));
    QVERIFY(security);
    QCOMPARE(security->title(), QStringLiteral("Security"));
    auto *choices = security->findChild<QComboBox *>(QStringLiteral("idleLockMinutes"));
    QVERIFY(choices);
    QCOMPARE(choices->count(), 4);
    const QList<int> expected = {5, 15, 30, 60};
    for (int i = 0; i < choices->count(); ++i) {
      QCOMPARE(choices->itemData(i).toInt(), expected.at(i));
      QVERIFY(!choices->itemText(i).contains(QStringLiteral("never"), Qt::CaseInsensitive));
    }
    QVERIFY(!choices->isEditable());
    QCOMPARE(choices->currentData().toInt(), minutes == 30 ? 60 : 30);

    f.advance(90);
    choices->setCurrentIndex(choices->findData(minutes));
    if (minutes == 15)
      screenshot(dialog, QStringLiteral("settings-security.png"));
    auto *timer = f.controller->idleTimerForTests();
    dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();

    // Applies immediately, without another timer tick or a restart.
    QCOMPARE(f.controller->session().idleTimeoutMinutes(), minutes);
    QCOMPARE(f.controller->idleTimerForTests(), timer);
    QCOMPARE(f.db->setting(QStringLiteral("idle_lock_minutes")), QString::number(minutes));
    const QDateTime last = f.controller->session().lastActivity();
    const qint64 remaining = qint64(minutes) * 60000 - last.msecsTo(f.clock);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in %1 min").arg((remaining + 59999) / 60000));

    f.reopen();
    QVERIFY(f.controller->start());
    QCOMPARE(f.controller->session().idleTimeoutMinutes(), minutes);
    QCOMPARE(f.db->setting(QStringLiteral("idle_lock_minutes")), QString::number(minutes));
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in %1 min").arg(minutes));

    f.advance(qint64(minutes) * 60 - 60);
    QVERIFY(f.notice()->isVisible());
    QCOMPARE(f.loginCount, 1);
    f.advance(60);
    QCOMPARE(f.loginCount, 2);
    QVERIFY(f.lockedWindowGone);
  }

  void invalidOrMissingIdleSettingDefaultsTo15_data() {
    QTest::addColumn<QString>("stored");
    QTest::newRow("missing") << QString();
    QTest::newRow("empty") << QStringLiteral("");
    QTest::newRow("zero") << QStringLiteral("0");
    QTest::newRow("negative") << QStringLiteral("-5");
    QTest::newRow("never") << QStringLiteral("never");
    QTest::newRow("unsupported") << QStringLiteral("10");
    QTest::newRow("fractional") << QStringLiteral("30.5");
    QTest::newRow("overflow") << QStringLiteral("999999999999");
  }

  void invalidOrMissingIdleSettingDefaultsTo15() {
    QFETCH(QString, stored);
    Fixture f;
    QVERIFY(f.create(stored));
    QVERIFY(f.controller->start());
    QCOMPARE(f.controller->session().idleTimeoutMinutes(), 15);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 15 min"));
    f.window()->showSettings();
    auto *dialog = f.window()->findChild<QDialog *>(QStringLiteral("settingsDialog"));
    QVERIFY(dialog);
    auto *choices = dialog->findChild<QComboBox *>(QStringLiteral("idleLockMinutes"));
    QVERIFY(choices);
    QCOMPARE(choices->currentData().toInt(), 15);

    // Cancel discards the selection.
    const QString before = f.db->setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("<missing>"));
    choices->setCurrentIndex(choices->findData(60));
    dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
    QCOMPARE(f.controller->session().idleTimeoutMinutes(), 15);
    QCOMPARE(f.db->setting(QStringLiteral("idle_lock_minutes"), QStringLiteral("<missing>")), before);

    f.advance(15 * 60);
    QCOMPARE(f.loginCount, 2);
  }

  void changingIdleSettingUpdatesVisibleNotice() {
    Fixture f;
    QVERIFY(f.create());
    QVERIFY(f.controller->start());

    auto saveSelection = [&](int minutes, qint64 secondsSinceActivity) {
      f.window()->showSettings();
      auto *dialog = f.window()->findChild<QDialog *>(QStringLiteral("settingsDialog"));
      QVERIFY(dialog);
      auto *choices = dialog->findChild<QComboBox *>(QStringLiteral("idleLockMinutes"));
      choices->setCurrentIndex(choices->findData(minutes));
      // Simulate the passage of time without delivering another timer tick.
      f.clock = f.clock.addSecs(secondsSinceActivity);
      dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    };

    saveSelection(5, 270);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 30 s"));
    QVERIFY(f.notice()->isVisible());
    QCOMPARE(f.noticeText(), QStringLiteral("Locking in 30 s"));

    saveSelection(30, 0);
    QCOMPARE(f.countdown()->text(), QStringLiteral("Locks in 26 min"));
    QVERIFY(!f.notice()->isVisible());

    // A shorter limit that has already elapsed locks immediately and removes
    // the open Settings dialog with the main window.
    QPointer<QDialog> staleDialog;
    f.window()->showSettings();
    staleDialog = f.window()->findChild<QDialog *>(QStringLiteral("settingsDialog"));
    QVERIFY(staleDialog);
    auto *choices = staleDialog->findChild<QComboBox *>(QStringLiteral("idleLockMinutes"));
    choices->setCurrentIndex(choices->findData(5));
    f.clock = f.clock.addSecs(31);
    staleDialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(f.loginCount, 2);
    QVERIFY(f.lockedWindowGone);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(staleDialog.isNull());
  }

  void actualTimerUpdatesCountdown() {
    Fixture f;
    QVERIFY(f.create());
    QVERIFY(f.controller->start());
    f.clock = f.clock.addSecs(14 * 60 + 5);
    QTRY_COMPARE_WITH_TIMEOUT(f.countdown()->text(), QStringLiteral("Locks in 55 s"), 3000);
    QVERIFY(f.notice()->isVisible());
  }
};

QTEST_MAIN(TstIdle)
#include "tst_idle.moc"
