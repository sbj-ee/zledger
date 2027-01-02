#pragma once

#include "LinuxUpdate.hpp"
#include "MacUpdate.hpp"
#include "Update.hpp"

#include <QDateTime>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QTemporaryDir>
#include <QUrl>

#include <functional>
#include <memory>

class QNetworkAccessManager;
class QFile;
class QWidget;
class QAction;
class QDialog;
class QProcess;

namespace zledger {

class UpdateChecker : public QObject {
  Q_OBJECT
public:
  enum class Outcome { Release, NoRelease, Error };
  struct Result {
    Outcome outcome = Outcome::Error;
    ReleaseInfo release;
    QString error;
  };

  static QString defaultApiUrl();
  explicit UpdateChecker(QObject *parent = nullptr);

  void setApiUrl(const QUrl &url) { m_url = url; }
  void check();
  bool isRunning() const { return m_reply != nullptr; }

signals:
  void finished(const zledger::UpdateChecker::Result &result);

private:
  void onFinished();
  QNetworkAccessManager *m_nam = nullptr;
  QPointer<QNetworkReply> m_reply;
  QUrl m_url;
};

class UpdateDownloader : public QObject {
  Q_OBJECT
public:
  explicit UpdateDownloader(QObject *parent = nullptr);
  ~UpdateDownloader() override;

  void setTarget(UpdatePlatform platform, const QString &arch);
  void start(const ReleaseInfo &release, const QString &dir);
  bool isRunning() const { return m_reply != nullptr; }
  // SHA256 from the signed SHA256SUMS, recorded after the package passed verification.
  QString verifiedSha256() const { return m_verifiedSha256; }

signals:
  void finished(bool ok, const QString &packagePath, const QString &error);

private:
  void fetch(const ReleaseAsset &asset, const QString &path);
  void onFinished();
  void fail(const QString &error);

  QNetworkAccessManager *m_nam = nullptr;
  QPointer<QNetworkReply> m_reply;
  QFile *m_file = nullptr;
  ReleaseAsset m_package;
  ReleaseAsset m_sums;
  ReleaseAsset m_sig;
  QByteArray m_sumsBytes;
  QString m_verifiedSha256;
  QString m_dir;
  QString m_current;
  int m_stage = 0;
  UpdatePlatform m_platform = UpdatePlatform::Other;
  QString m_arch;
};

class Updater : public QObject {
  Q_OBJECT
public:
  using InstallDone = std::function<void(const linuxupdate::Result &)>;
  using InstallRunner = std::function<void(const linuxupdate::Command &, InstallDone)>;
  using PkexecFinder = std::function<QString()>;

  explicit Updater(QWidget *parentWindow, QObject *parent = nullptr);
  ~Updater() override;

  void checkNow();
  void scheduleStartupCheck(int delayMs = 3000);
  static bool checkAtStartupEnabled();
  static void setCheckAtStartupEnabled(bool on);

  void setApiUrl(const QUrl &url);
  void setCurrentVersionForTests(const QString &version) { m_currentVersion = version; }
  void setTargetForTests(UpdatePlatform platform, const QString &arch);
  UpdateTarget effectiveTarget() const;
  // Tests use a private temp root; production always leaves this empty and
  // uses QDir::tempPath().
  void setTempRootForTests(const QString &root) { m_tempRootForTests = root; }
  static void cleanupStaleTempDirs(const QDateTime &now = QDateTime::currentDateTimeUtc(),
                                   const QString &tempRoot = QString(),
                                   const QString &activeDir = QString());
  QString lastMessage() const { return m_lastMessage; }

  // Tests substitute the locator and the runner; they never run pkexec.
  // Also enables the Linux installer flow in tests on other platforms.
  void setLinuxInstallerForTests(PkexecFinder finder, InstallRunner runner);
  static bool restartPending();
  static void setRestartPending(bool pending);

  // Enables the macOS installer with a test bundle and command runner.
  void setMacInstallerForTests(const QString &bundle, macupdate::Runner runner = {});
  static QString macUpdatedBundle();
  static QString macKeptPackage();
  static void resetMacUpdateForTests();

signals:
  void checkFinished(bool offered);
  void downloadFinished(bool ok, const QString &message);
  void restartRequested();

private:
  void startCheck(bool manual);
  void onCheckFinished(const UpdateChecker::Result &result);
  void offer();
  void startDownload();
  void onDownloadFinished(bool ok, const QString &packagePath, const QString &error);
  void installVerified(const QString &packagePath);
  void installMac(const QString &packagePath);
  void finishMacInstall(const QString &packagePath, const macupdate::Result &result);
  void showMacFallback(const QString &packagePath, const QString &reason);
  void offerMacRestart();
  void installLinux(const QString &packagePath);
  void runLinuxInstaller(const linuxupdate::Command &command, InstallDone done);
  void finishLinuxInstall(const linuxupdate::Result &result);
  void showLinuxFallback(linuxupdate::Status status, const QString &packagePath,
                         const linuxupdate::Result &result = linuxupdate::Result());
  void keepVerifiedPackage(const QString &packagePath);
  QString tempRoot() const;
  void showMessage(const QString &title, const QString &text);

  QWidget *m_window = nullptr;
  UpdateChecker *m_checker = nullptr;
  UpdateDownloader *m_downloader = nullptr;
  std::unique_ptr<QTemporaryDir> m_tmp;
  QString m_tempRootForTests;
  ReleaseInfo m_release;
  QString m_currentVersion;
  QString m_lastMessage;
  bool m_manual = false;
  bool m_startupScheduled = false;
  bool m_targetSet = false;
  UpdatePlatform m_platform = UpdatePlatform::Other;
  QString m_arch;
  PkexecFinder m_findPkexec;
  InstallRunner m_installRunner;
  std::shared_ptr<QTemporaryDir> m_installDir;
  QPointer<QDialog> m_installProgress;
  QPointer<QProcess> m_installProcess;
  QString m_installPackage;
  bool m_installing = false;
  bool m_macForTests = false;
  QString m_macBundleForTests;
  macupdate::Runner m_macRunnerForTests;
  std::shared_ptr<macupdate::Control> m_macControl;
};

} // namespace zledger
