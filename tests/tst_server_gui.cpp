// GUI tests for client server mode, headless (offscreen), against a local
// zledgerd started by the test. Synthetic data only.
#include "AppController.hpp"
#include "Backup.hpp"
#include "Database.hpp"
#include "MainWindow.hpp"
#include "QuoteService.hpp"
#include "FakeQuoteProvider.hpp"
#include "ServerClient.hpp"
#include "ServerMode.hpp"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QInputDialog>
#include <QMessageBox>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QTableWidget>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic gui server password");
const QString kLogin = QStringLiteral("owner@example.com");
} // namespace

class TstServerGui : public QObject {
  Q_OBJECT
  QTemporaryDir m_dir;
  QProcess m_server;
  QString m_state;
  quint16 m_port = 0;
  qint64 m_account = 0;

  QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_port); }

  bool tool(const QStringList &args, const QByteArray &in = {}) {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), QStringList{QStringLiteral("--state-dir"), m_state} + args);
    if (!p.waitForStarted(5000))
      return false;
    if (!in.isEmpty())
      p.write(in);
    p.closeWriteChannel();
    return p.waitForFinished(60000) && p.exitCode() == 0;
  }

  QString pairingCode() {
    QProcess p;
    p.start(QStringLiteral(ZLEDGERD_BINARY), {QStringLiteral("--state-dir"), m_state, QStringLiteral("pair")});
    if (!p.waitForFinished(10000))
      return {};
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    const QString marker = QStringLiteral("Pairing code: ");
    return out.mid(out.indexOf(marker) + marker.size()).split(' ').first().trimmed();
  }

  bool startServer() {
    m_server.start(QStringLiteral(ZLEDGERD_BINARY),
                   {QStringLiteral("--state-dir"), m_state, QStringLiteral("--port"), QString::number(m_port),
                    QStringLiteral("--allowed-login"), kLogin});
    if (!m_server.waitForStarted(5000))
      return false;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000) {
      if (rawClient()->status().reached())
        return true;
      QTest::qWait(100);
    }
    return false;
  }

  void stopServer() {
    if (m_server.state() == QProcess::NotRunning)
      return;
    m_server.terminate();
    if (!m_server.waitForFinished(10000)) {
      m_server.kill();
      m_server.waitForFinished(5000);
    }
  }

  std::unique_ptr<ServerClient> rawClient() {
    auto c = std::make_unique<ServerClient>(QUrl(url()));
    c->setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    return c;
  }

  // Pairs a device and stores its token the way the Settings dialog does.
  bool pairDevice(const QString &name) {
    ServerClient c{QUrl(url())};
    c.setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    const QString code = pairingCode();
    ServerReply r = c.pair(code, name, kPassword);
    if (r.status != 201)
      return false;
    ServerConfig cfg;
    cfg.url = url();
    cfg.device = name;
    cfg.paired = true;
    cfg.save();
    return saveToken(c.token(), kPassword);
  }

private slots:
  void initTestCase() {
    QVERIFY(m_dir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("zledger-gui-test"));
    m_state = m_dir.filePath("state");
    QVERIFY(QDir().mkpath(m_state));
    QVERIFY(tool({"init", "--password-stdin"}, kPassword.toUtf8() + "\n"));
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
    m_port = probe.serverPort();
    probe.close();
    QVERIFY(startServer());
  }

  void cleanupTestCase() { stopServer(); }

  void pairAddAndEditEntry() {
    QVERIFY(pairDevice(QStringLiteral("gui-a")));
    QVERIFY(ServerConfig::load().configured());
    QString token;
    QVERIFY(loadToken(kPassword, &token, nullptr));
    QVERIFY(!token.isEmpty());

    Database db;
    ServerSession session(db, ServerConfig::load());
    session.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString message;
    const auto st = session.start(kPassword, &message);
    QCOMPARE(st, ServerSession::Start::Online);
    Account a;
    a.name = QStringLiteral("Sample Checking");
    a.type = AccountType::Bank;
    a.openingDate = QDate(2026, 1, 1);
    const auto id = db.addAccount(a);
    QVERIFY(id.has_value());
    m_account = *id;

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.showAccount(m_account);

    // Add through the entry dialog.
    QString failure;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = QApplication::activeModalWidget();
      if (!dialog || dialog->objectName() != QLatin1String("bankEntryDialog")) {
        failure = QStringLiteral("entry dialog did not open");
        if (dialog) dialog->close();
        return;
      }
      dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"))->setText(QStringLiteral("GUI deposit"));
      dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->setText(QStringLiteral("25.00"));
      QTest::mouseClick(dialog->findChild<QPushButton *>(QStringLiteral("saveButton")), Qt::LeftButton);
      // Adding keeps the dialog open for the next entry; close it.
      if (dialog->isVisible() && dialog->findChild<QLineEdit *>(QStringLiteral("entryDescription"))->text().isEmpty() &&
          dialog->findChild<QLineEdit *>(QStringLiteral("entryAmount"))->text().isEmpty()) {
        dialog->close();
      } else if (dialog->isVisible()) {
        failure = QStringLiteral("save failed: ") + dialog->findChild<QLabel *>(QStringLiteral("editorError"))->text();
        for (auto *l : dialog->findChildren<QLabel *>())
          if (l->isVisible() && !l->text().isEmpty())
            failure += QStringLiteral(" [") + l->objectName() + QStringLiteral(": ") + l->text() + QStringLiteral("]");
        dialog->close();
      }
    });
    w.findChild<QAction *>(QStringLiteral("newEntryAction"))->trigger();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));

    auto check = rawClient();
    check->setToken(token);
    ServerReply snap = check->snapshot();
    QCOMPARE(snap.object.value("bank_entries").toArray().size(), 1);
    QJsonObject e = snap.object.value("bank_entries").toArray().first().toObject();
    QCOMPARE(e.value("description").toString(), QStringLiteral("GUI deposit"));
    QCOMPARE(e.value("amount_cents").toInteger(), 2500);
    QCOMPARE(db.bankEntries(m_account).size(), 1);

    // Edit through the writer path the dialog uses.
    BankEntry edited = db.bankEntries(m_account).first();
    edited.amount = 2600;
    QVERIFY2(db.updateBankEntry(edited), qPrintable(db.lastError()));
    snap = check->snapshot();
    QCOMPARE(snap.object.value("bank_entries").toArray().first().toObject().value("amount_cents").toInteger(), 2600);
    QCOMPARE(db.bankEntries(m_account).first().amount, 2600);
  }

  void secondClientSeesChangeThroughLongPoll() {
    Database dbA, dbB;
    ServerSession a(dbA, ServerConfig::load());
    ServerSession b(dbB, ServerConfig::load());
    a.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    b.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(a.start(kPassword, &msg), ServerSession::Start::Online);
    QCOMPARE(b.start(kPassword, &msg), ServerSession::Start::Online);
    QSignalSpy spy(&b, &ServerSession::ledgerChanged);
    BankEntry e;
    e.accountId = m_account;
    e.date = QDate(2026, 12, 10);
    e.description = QStringLiteral("From A");
    e.amount = 100;
    QVERIFY(dbA.addBankEntry(e).has_value());
    // wait() only reports a signal emitted after it starts; the long poll may
    // already have delivered the change.
    QVERIFY(spy.count() > 0 || spy.wait(10000));
    bool found = false;
    for (const BankEntry &x : dbB.bankEntries(m_account))
      found = found || x.description == QStringLiteral("From A");
    QVERIFY(found);
  }

  void conflictIsReported() {
    Database dbA, dbB;
    ServerSession a(dbA, ServerConfig::load());
    ServerSession b(dbB, ServerConfig::load());
    a.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    b.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(a.start(kPassword, &msg), ServerSession::Start::Online);
    QCOMPARE(b.start(kPassword, &msg), ServerSession::Start::Online);
    auto find = [](Database &db, qint64 acct) {
      for (const BankEntry &x : db.bankEntries(acct))
        if (x.description == QStringLiteral("From A"))
          return x;
      return BankEntry{};
    };
    BankEntry ea = find(dbA, m_account);
    BankEntry eb = find(dbB, m_account);
    QVERIFY(ea.id > 0);
    QSignalSpy conflicts(&a, &ServerSession::conflict);
    // Hold A's live updates so A still edits from the version it loaded.
    a.stopLongPoll();
    eb.notes = QStringLiteral("edited by B");
    QVERIFY(dbB.updateBankEntry(eb));
    ea.notes = QStringLiteral("edited by A");
    QVERIFY(!dbA.updateBankEntry(ea));
    QCOMPARE(conflicts.count(), 1);
    QVERIFY(conflicts.first().first().toString().contains(QStringLiteral("edited by B")));
    QCOMPARE(find(dbA, m_account).notes, QStringLiteral("edited by B"));
  }

  void serverDownShowsReadOnlyThenRecovers() {
    Database db;
    ServerSession s(db, ServerConfig::load());
    s.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(s.start(kPassword, &msg), ServerSession::Start::Online);
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    connect(&s, &ServerSession::bannerChanged, &w, &MainWindow::setServerBanner);
    connect(&s, &ServerSession::readOnlyChanged, &w, [&w](bool ro) { w.setReadOnlyMode(ro); });
    w.show();

    stopServer();
    BankEntry e;
    e.accountId = m_account;
    e.date = QDate(2026, 12, 11);
    e.description = QStringLiteral("While down");
    e.amount = 1;
    // The long poll notices the loss, or the failed command does.
    QTRY_VERIFY_WITH_TIMEOUT(s.readOnly() || !db.addBankEntry(e).has_value(), 30000);
    QVERIFY(s.readOnly());
    QVERIFY(w.readOnlyMode());
    auto *banner = w.findChild<QLabel *>(QStringLiteral("serverBanner"));
    QVERIFY(banner && banner->isVisible());
    QVERIFY(banner->text().startsWith(QStringLiteral("Offline copy from ")));
    QVERIFY(banner->text().contains(QStringLiteral("Read-only")));
    QVERIFY(!db.addBankEntry(e).has_value());

    QVERIFY(startServer());
    QTRY_VERIFY_WITH_TIMEOUT(!s.readOnly(), 20000);
    QVERIFY(!w.readOnlyMode());
    QVERIFY(!banner->isVisible());
    QVERIFY(db.addBankEntry(e).has_value());
    bool found = false;
    for (const BankEntry &x : db.bankEntries(m_account))
      found = found || x.description == QStringLiteral("While down");
    QVERIFY(found);
    // The edit made while down was not queued: exactly one such entry.
    int count = 0;
    for (const BankEntry &x : db.bankEntries(m_account))
      count += x.description == QStringLiteral("While down") ? 1 : 0;
    QCOMPARE(count, 1);
  }

  void editOfBumpedRowAfterFreshLoadHasNoFalseConflict() {
    // Another device edits the row twice, so the server version is at least 3.
    Database dbB;
    ServerSession b(dbB, ServerConfig::load());
    b.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(b.start(kPassword, &msg), ServerSession::Start::Online);
    auto find = [](Database &db, qint64 acct) {
      for (const BankEntry &x : db.bankEntries(acct))
        if (x.description == QStringLiteral("GUI deposit"))
          return x;
      return BankEntry{};
    };
    for (const QString &note : {QStringLiteral("bump one"), QStringLiteral("bump two")}) {
      BankEntry x = find(dbB, m_account);
      QVERIFY(x.id > 0);
      x.notes = note;
      QVERIFY2(dbB.updateBankEntry(x), qPrintable(dbB.lastError()));
    }
    QVERIFY(dbB.rowVersion(QStringLiteral("bank_entries"), find(dbB, m_account).id) >= 3);

    // A fresh client loads the snapshot and edits that row.
    Database dbA;
    ServerSession a(dbA, ServerConfig::load());
    a.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QCOMPARE(a.start(kPassword, &msg), ServerSession::Start::Online);
    BankEntry y = find(dbA, m_account);
    QVERIFY(y.id > 0);
    QCOMPARE(dbA.loadedRowVersion(QStringLiteral("bank_entries"), y.id),
             dbB.rowVersion(QStringLiteral("bank_entries"), y.id));
    QSignalSpy conflicts(&a, &ServerSession::conflict);
    y.notes = QStringLiteral("edited after fresh load");
    QVERIFY2(dbA.updateBankEntry(y), qPrintable(dbA.lastError()));
    QCOMPARE(conflicts.count(), 0);
    QCOMPARE(find(dbA, m_account).notes, QStringLiteral("edited after fresh load"));

    // Account, holding and transfer versions are restored too.
    const auto accounts = dbA.accounts();
    QVERIFY(!accounts.isEmpty());
    QCOMPARE(dbA.loadedRowVersion(QStringLiteral("accounts"), m_account),
             dbB.rowVersion(QStringLiteral("accounts"), m_account));
  }

  void historyViewShowsServerHistory() {
    Database db;
    ServerSession s(db, ServerConfig::load());
    s.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(s.start(kPassword, &msg), ServerSession::Start::Online);
    BankEntry target;
    for (const BankEntry &x : db.bankEntries(m_account))
      if (x.description == QStringLiteral("GUI deposit"))
        target = x;
    QVERIFY(target.id > 0);
    const int expected = db.liveEntryHistory(EntryKind::Bank, target.id).size();
    QVERIFY(expected >= 2); // created, then edited

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.show();
    w.showAccount(m_account);
    auto *table = w.findChild<QTableWidget *>(QStringLiteral("bankEntries"));
    QVERIFY(table);
    int row = -1;
    for (int r = 0; r < table->rowCount(); ++r)
      for (int c = 0; c < table->columnCount(); ++c)
        if (table->item(r, c) && table->item(r, c)->text() == QStringLiteral("GUI deposit"))
          row = r;
    QVERIFY(row >= 0);
    table->selectRow(row);
    table->setCurrentCell(row, 0);

    int rows = -1;
    QString note;
    QTimer::singleShot(0, &w, [&] {
      auto *dialog = QApplication::activeModalWidget();
      if (!dialog || dialog->objectName() != QLatin1String("entryHistoryDialog")) {
        if (dialog) dialog->close();
        return;
      }
      rows = dialog->findChild<QTableWidget *>(QStringLiteral("entryHistory"))->rowCount();
      note = dialog->findChild<QLabel *>(QStringLiteral("entryHistoryNote"))->text();
      dialog->close();
    });
    w.findChild<QAction *>(QStringLiteral("entryHistoryAction"))->trigger();
    QVERIFY(rows > 0);
    QVERIFY2(!note.contains(QStringLiteral("No changes recorded")), qPrintable(note));
    // fillHistory shows one row per recorded change, diffed against the next snapshot or current row.
    QCOMPARE(rows, expected);
    // Confirm the server history endpoint reports the same number of rows.
    auto check = rawClient();
    QString token;
    QVERIFY(loadToken(kPassword, &token, nullptr));
    check->setToken(token);
    const ServerReply hr = check->request("GET", QStringLiteral("/v1/history/bank/%1").arg(target.id));
    QVERIFY2(hr.ok(), qPrintable(hr.message()));
    QCOMPARE(hr.array.size(), expected);
  }

  void quotesAndPriceHistoryGoThroughTheServer() {
    Database db;
    ServerSession s(db, ServerConfig::load());
    s.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(s.start(kPassword, &msg), ServerSession::Start::Online);
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    QVERIFY(db.setSetting(QStringLiteral("quote_refresh_failure:ZZZZ"), QStringLiteral("no quote received")));
    QCOMPARE(db.setting(QStringLiteral("quote_refresh_failure:ZZZZ")), QStringLiteral("no quote received"));
    // Verify the failure setting round-trips to a second client.
    {
      Database dbFail;
      ServerSession sFail(dbFail, ServerConfig::load());
      sFail.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
      QCOMPARE(sFail.start(kPassword, &msg), ServerSession::Start::Online);
      QCOMPARE(dbFail.setting(QStringLiteral("quote_refresh_failure:ZZZZ")), QStringLiteral("no quote received"));
    }

    Quote q;
    q.symbol = QStringLiteral("ZZZZ");
    q.price = 123400;
    q.time = QDateTime(QDate(2026, 12, 30), QTime(15, 0));
    QVERIFY(quotes.storeQuote(q, QDateTime::currentDateTime()));
    // A stored quote clears the shared failure note on the server.
    QVERIFY(db.setting(QStringLiteral("quote_refresh_failure:ZZZZ")).isEmpty());

    const QVector<DailyClose> closes{{QDate(2026, 12, 29), 120000}, {QDate(2026, 12, 30), 123400}};
    QVERIFY(quotes.storeCloses(QStringLiteral("ZZZZ"), closes));

    auto check = rawClient();
    QString token;
    QVERIFY(loadToken(kPassword, &token, nullptr));
    check->setToken(token);
    const ServerReply snap = check->snapshot();
    bool quoteSeen = false;
    for (const auto &v : snap.object.value("quotes").toArray())
      quoteSeen = quoteSeen || (v.toObject().value("symbol").toString() == QStringLiteral("ZZZZ") &&
                                v.toObject().value("price_e4").toInteger() == 123400);
    QVERIFY(quoteSeen);
    int closeCount = 0;
    for (const auto &v : snap.object.value("price_history").toArray())
      closeCount += v.toObject().value("symbol").toString() == QStringLiteral("ZZZZ") ? 1 : 0;
    QCOMPARE(closeCount, 2);
    QVERIFY(snap.object.value("settings").toObject().value(QStringLiteral("quote_refresh_failure:ZZZZ")).toString().isEmpty());

    // A second client sees the same quote, price history, and cleared failure note.
    Database db2;
    ServerSession s2(db2, ServerConfig::load());
    s2.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QCOMPARE(s2.start(kPassword, &msg), ServerSession::Start::Online);
    QuoteService quotes2(db2, fake);
    QCOMPARE(quotes2.history(QStringLiteral("ZZZZ")).size(), 2);
    QVERIFY(db2.setting(QStringLiteral("quote_refresh_failure:ZZZZ")).isEmpty());
  }

  void serverModeBackUpNowAndAutomatic() {
    Database db;
    ServerSession session(db, ServerConfig::load());
    session.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(session.start(kPassword, &msg), ServerSession::Start::Online);
    QVERIFY(!db.isEncrypted());

    const QString backupDir = m_dir.filePath("client-box-backups");
    QVERIFY(db.setSetting(QLatin1String(Backup::kFolderSetting), backupDir));

    BackupScheduler scheduler(db);
    scheduler.setRemoteBackupProvider([&session](QByteArray &bytes, QString *error, bool automatic) {
      return session.downloadBackup(bytes, error, automatic);
    });
    QVERIFY(scheduler.canBackUp());

    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    MainWindow w(db, quotes);
    w.setBackupScheduler(&scheduler);
    w.show();

    // 1. Manual Back Up Now in server mode writes an encrypted, restorable backup.
    QString dialogTitle;
    QTimer modalCloser;
    modalCloser.setInterval(25);
    connect(&modalCloser, &QTimer::timeout, &w, [&] {
      if (auto *dlg = QApplication::activeModalWidget()) {
        dialogTitle = dlg->windowTitle();
        dlg->close();
        modalCloser.stop();
      }
    });
    modalCloser.start();
    w.findChild<QAction *>(QStringLiteral("backUpNowAction"))->trigger();
    modalCloser.stop();
    QCOMPARE(dialogTitle, QStringLiteral("Backup Saved"));
    const QStringList files = QDir(backupDir).entryList({"*.zledger-backup"}, QDir::Files);
    QCOMPARE(files.size(), 1);
    QVERIFY(Backup::lastBackupUtc(db).isValid());

    // Verify the downloaded backup decrypts, summarizes, and restores cleanly.
    const QString backupPath = QDir(backupDir).filePath(files.first());
    auto opened = Backup::openBackup(backupPath, kPassword);
    QCOMPARE(opened.reason, Backup::Reason::Ok);
    Backup::Summary summary;
    QString err;
    QVERIFY2(Backup::summarize(opened, &summary, &err), qPrintable(err));
    QVERIFY(summary.accounts >= 1);
    QVERIFY(summary.entries >= 1);

    Database restoreTarget;
    const QString restorePath = m_dir.filePath("restored-from-server.sqlite");
    restoreTarget.attachEncryptedPath(restorePath);
    AuthManager auth(restoreTarget);
    QVERIFY(auth.setUp(kPassword));
    restoreTarget.close();
    QVERIFY(restoreTarget.unlockEncrypted(restorePath, kPassword));
    const auto restored = Backup::restore(restoreTarget, opened, kPassword, QDateTime::currentDateTime());
    opened.wipe();
    QVERIFY2(restored.ok, qPrintable(restored.error));
    QCOMPARE(restoreTarget.accounts().size(), summary.accounts);
    restoreTarget.close();

    // 2. Automatic backup on close skips when unchanged, runs when changed.
    QVERIFY(!scheduler.backupBeforeClose());
    const QStringList beforeCloseFiles = QDir(backupDir).entryList({"*.zledger-backup"}, QDir::Files, QDir::Name);
    BankEntry extra;
    extra.accountId = m_account;
    extra.date = QDate(2027, 1, 2);
    extra.description = QStringLiteral("Backup trigger entry");
    extra.amount = 4200;
    QVERIFY(db.addBankEntry(extra).has_value());
    QTest::qWait(20);
    QVERIFY(scheduler.backupBeforeClose());
    const QStringList afterCloseFiles = QDir(backupDir).entryList({"*.zledger-backup"}, QDir::Files, QDir::Name);
    QVERIFY(afterCloseFiles != beforeCloseFiles);
    QCOMPARE(afterCloseFiles.size(), 1); // same day pruned to newest

    // 3. Daily automatic backup runs when clock advances >24 hours (distinct day -> 2 files kept).
    const QDateTime future = QDateTime::currentDateTime().addDays(2);
    scheduler.setClockForTests([future] { return future; });
    QVERIFY(scheduler.runDailyIfDue());
    QCOMPARE(QDir(backupDir).entryList({"*.zledger-backup"}, QDir::Files).size(), 2);

    // 4. When the server is unreachable, Back Up Now fails with a clear connection error.
    stopServer();
    QString errPath, errMsg;
    QVERIFY(!scheduler.backUpNow(&errPath, &errMsg));
    QVERIFY2(errMsg.contains(QStringLiteral("Could not reach the zledger server")), qPrintable(errMsg));
    QVERIFY(!errMsg.contains(QStringLiteral("ledger is not open")));
    QVERIFY(startServer());
  }

  void appControllerStartupUsesTheServer() {
    Database db;
    FakeQuoteProvider fake;
    AppController controller(db, fake);
    controller.setServerExtraHeaderForTests("Tailscale-User-Login", kLogin.toUtf8());
    bool prompted = false;
    bool timedOut = false;
    QString unexpectedModal;
    QTimer modalPoll;
    modalPoll.setInterval(50);
    connect(&modalPoll, &QTimer::timeout, &controller, [&] {
      QWidget *m = QApplication::activeModalWidget();
      if (!m || !m->isVisible())
        return;
      if (auto *input = qobject_cast<QInputDialog *>(m)) {
        prompted = true;
        input->setTextValue(kPassword);
        input->accept();
      } else if (auto *box = qobject_cast<QMessageBox *>(m)) {
        unexpectedModal = box->text();
        box->reject();
      }
    });
    modalPoll.start();
    QTimer watchdog;
    watchdog.setSingleShot(true);
    connect(&watchdog, &QTimer::timeout, &controller, [&] {
      timedOut = true;
      if (QWidget *m = QApplication::activeModalWidget())
        m->close();
    });
    watchdog.start(20000);
    const bool started = controller.start();
    modalPoll.stop();
    watchdog.stop();
    QVERIFY2(!timedOut, "AppController::start() timed out");
    QVERIFY2(unexpectedModal.isEmpty(), qPrintable(unexpectedModal));
    QVERIFY(started);
    QVERIFY(prompted);
    QVERIFY(db.ledgerWriter() != nullptr);
    MainWindow *w = controller.mainWindow();
    QVERIFY(w);
    QVERIFY(!w->readOnlyMode());
    bool found = false;
    for (const Account &a : db.accounts())
      found = found || a.id == m_account;
    QVERIFY(found);
    BankEntry e;
    e.accountId = m_account;
    e.date = QDate(2026, 12, 20);
    e.description = QStringLiteral("Through AppController");
    e.amount = 500;
    QVERIFY2(db.addBankEntry(e).has_value(), qPrintable(db.lastError()));
    auto check = rawClient();
    QString token;
    QVERIFY(loadToken(kPassword, &token, nullptr));
    check->setToken(token);
    bool onServer = false;
    for (const auto &v : check->snapshot().object.value("bank_entries").toArray())
      onServer = onServer || v.toObject().value("description").toString() == QStringLiteral("Through AppController");
    QVERIFY(onServer);
  }

  void reconcileSuccessAndRefusal() {
    Database db;
    ServerSession s(db, ServerConfig::load());
    s.client().setExtraHeader("Tailscale-User-Login", kLogin.toUtf8());
    QString msg;
    QCOMPARE(s.start(kPassword, &msg), ServerSession::Start::Online);
    QVector<qint64> ids;
    Cents sum = 0;
    for (BankEntry x : db.bankEntries(m_account)) {
      if (!x.cleared) {
        x.cleared = true;
        QVERIFY2(db.updateBankEntry(x), qPrintable(db.lastError()));
      }
      ids.append(x.id);
      sum += x.amount;
    }
    QVERIFY(!ids.isEmpty());
    QVERIFY(!db.finishReconcile(m_account, QDate(2027, 1, 2), sum + 1, ids));
    QVERIFY(!db.lastError().isEmpty());
    for (const BankEntry &x : db.bankEntries(m_account))
      QVERIFY(!x.reconciled);
    QVERIFY2(db.finishReconcile(m_account, QDate(2027, 1, 2), sum, ids), qPrintable(db.lastError()));
    for (const BankEntry &x : db.bankEntries(m_account))
      QVERIFY(x.reconciled);
    QCOMPARE(db.reconcileHistory(m_account).size(), 1);
  }
};

QTEST_MAIN(TstServerGui)
#include "tst_server_gui.moc"
