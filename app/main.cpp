#include "AppController.hpp"
#include "Database.hpp"
#include "Theme.hpp"
#include "YahooChartProvider.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QMessageBox>

#include <sodium.h>

#if !defined(Q_OS_MACOS)
#include "LinuxUpdate.hpp"
#include "Updater.hpp"
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#endif

#if defined(Q_OS_MACOS)
#include "MacUpdate.hpp"
#include "Updater.hpp"
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>
#endif

#include "version.hpp"

using namespace zledger;

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QCoreApplication::setApplicationName(QStringLiteral("zledger"));
  QCoreApplication::setApplicationVersion(QLatin1String(kVersionString));
  QCoreApplication::setOrganizationDomain(QStringLiteral("example.com"));
  QGuiApplication::setDesktopFileName(QStringLiteral("zledger"));
  QIcon appIcon;
  for (const int size : {16, 24, 32, 48, 64, 128, 256, 512})
    appIcon.addFile(QStringLiteral(":/zledger/icons/zledger-%1.png").arg(size), QSize(size, size));
  QApplication::setWindowIcon(appIcon);

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("zledger — a simple personal ledger"));
  parser.addHelpOption();
  parser.addVersionOption();
  QCommandLineOption dbOption(QStringLiteral("database"), QStringLiteral("Ledger database file."),
                              QStringLiteral("path"));
  parser.addOption(dbOption);
  parser.process(app);
#if defined(Q_OS_MACOS)
  const QString macBundle = macupdate::bundleOf(QCoreApplication::applicationFilePath());
#endif
  // sodium_init() returns 0 on success and 1 if already initialized.
  if (sodium_init() < 0) {
    QString text = QStringLiteral("Could not initialize libsodium. zledger cannot start.");
#if defined(Q_OS_MACOS)
    const macupdate::Recovery recovery = macupdate::recover(macBundle, QLatin1String(kVersionString), true);
    if (recovery.restored)
      text += QStringLiteral("\nThe previous version of zledger was restored.");
    else if (recovery.restoreFailed)
      text += QLatin1Char('\n') + recovery.error;
#endif
    QMessageBox::critical(nullptr, QStringLiteral("zledger"), text);
    return 1;
  }
  theme::loadFontSize();
  theme::apply(app);

  Database db;
  const QString path = parser.isSet(dbOption) ? parser.value(dbOption) : Database::defaultPath();
  // Only the encrypted file is opened, after the user enters the password.
  db.attachEncryptedPath(path);

  YahooChartProvider provider;
  AppController controller(db, provider);
  if (!controller.start())
    return 0;
#if defined(Q_OS_MACOS)
  // The new version has started and signed in. Remove the previous copy once
  // the event loop is running.
  QTimer::singleShot(0, &app, [macBundle] {
    macupdate::recover(macBundle, QLatin1String(kVersionString));
  });
#endif
  const int result = app.exec();
  // Normal quit: back up before the final save and close.
  controller.backupOnClose();
  if (db.isEncrypted() && !db.save(true)) {
    QMessageBox::critical(nullptr, QStringLiteral("zledger"),
                          QStringLiteral("Could not save the encrypted ledger:\n%1").arg(db.lastError()));
    return 1;
  }
  db.close();
#if !defined(Q_OS_MACOS)
  // Relaunch only after the normal quit path has backed up, saved and closed the ledger.
  if (Updater::restartPending()) {
    QStringList args;
    if (parser.isSet(dbOption))
      args << QStringLiteral("--database") << QFileInfo(path).absoluteFilePath();
    const QString binary = linuxupdate::installedBinary();
    if (!QProcess::startDetached(binary, args, QDir::homePath())) {
      QMessageBox::warning(nullptr, QStringLiteral("Restart zledger"),
                           QStringLiteral("zledger was updated, but %1 couldn't be started. Start zledger again "
                                          "manually.")
                               .arg(binary));
    }
  }
#else
  // Relaunch only after the normal quit path has backed up, saved and closed the ledger.
  if (Updater::restartPending() && !Updater::macUpdatedBundle().isEmpty()) {
    const QString bundle = Updater::macUpdatedBundle();
    const macupdate::Command command =
        macupdate::restartCommand(bundle, parser.isSet(dbOption) ? QFileInfo(path).absoluteFilePath() : QString());
    QProcess process;
    process.setWorkingDirectory(QDir::homePath());
    process.start(command.program, command.arguments);
    process.closeWriteChannel();
    const bool launched = process.waitForFinished(command.timeoutMs) && process.exitStatus() == QProcess::NormalExit &&
                          process.exitCode() == 0;
    if (!launched) {
      if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(5000);
      }
      QString error;
      const bool restored = macupdate::rollback(bundle, &error);
      QString text = QStringLiteral("zledger was updated, but %1 couldn't be started.").arg(bundle);
      if (restored) {
        text += QStringLiteral(" The previous version was restored. ");
        const QString package = Updater::macKeptPackage();
        if (!package.isEmpty())
          text += QStringLiteral("Open %1 and drag zledger.app to Applications, or start zledger again manually.")
                      .arg(package);
        else
          text += QStringLiteral("Start zledger again manually.");
      } else {
        text += QStringLiteral(" %1 Start zledger again manually.").arg(error);
      }
      QMessageBox::warning(nullptr, QStringLiteral("Restart zledger"), text.simplified());
    }
  }
#endif
  return result;
}
