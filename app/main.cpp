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
  // sodium_init() returns 0 on success and 1 if already initialized.
  if (sodium_init() < 0) {
    QMessageBox::critical(nullptr, QStringLiteral("zledger"),
                          QStringLiteral("Could not initialize libsodium. zledger cannot start."));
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
#endif
  return result;
}
