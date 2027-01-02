#include "Updater.hpp"

#include "Minisign.hpp"
#include "Theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <cerrno>
#include <exception>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "version.hpp"

namespace zledger {
namespace {

QNetworkRequest makeRequest(const QUrl &url, const QByteArray &accept) {
  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("zledger/") + QByteArray(kVersionString));
  req.setRawHeader("Accept", accept);
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  req.setTransferTimeout(15000);
  return req;
}

QString failureReason(QNetworkReply *reply) {
  const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (status == 404)
    return QStringLiteral("No published zledger release was found on GitHub.");
  if (status == 403 || status == 429)
    return QStringLiteral("GitHub refused the update check (HTTP %1). Try again later.").arg(status);
  if (status >= 400)
    return QStringLiteral("GitHub answered the update check with HTTP %1.").arg(status);
  if (reply->error() == QNetworkReply::OperationCanceledError || reply->error() == QNetworkReply::TimeoutError)
    return QStringLiteral("The update check timed out. Check the network connection and try again.");
  return QStringLiteral("Couldn't reach GitHub to check for updates.");
}

class UpdateDialog : public QDialog {
public:
  enum Choice { Later = 0, Install = 1, Skip = 2 };

  UpdateDialog(const ReleaseInfo &release, const QString &currentVersion, UpdatePlatform platform,
               const QString &arch, QWidget *parent)
      : QDialog(parent) {
    theme::apply(this);
    setObjectName(QStringLiteral("updateDialog"));
    setWindowTitle(QStringLiteral("Update Available"));
    auto *layout = new QVBoxLayout(this);
    auto *heading = new QLabel(QStringLiteral("<h3>zledger %1 is available</h3>").arg(release.tag.toHtmlEscaped()));
    heading->setObjectName(QStringLiteral("updateHeading"));
    layout->addWidget(heading);
    auto *sub = new QLabel(QStringLiteral("You have %1.").arg(currentVersion.toHtmlEscaped()));
    sub->setObjectName(QStringLiteral("updateSubheading"));
    sub->setWordWrap(true);
    layout->addWidget(sub);

    auto *notes = new QTextBrowser(this);
    notes->setObjectName(QStringLiteral("releaseNotes"));
    notes->setOpenLinks(false);
    notes->setMarkdown(release.notes.trimmed().isEmpty() ? QStringLiteral("*No release notes.*") : release.notes);
    notes->setMinimumSize(theme::scaled(520), theme::scaled(220));
    layout->addWidget(notes, 1);

    const auto pkg = selectPackageAsset(release, platform, arch);
    const bool installable = pkg && release.checksumAsset() && release.signatureAsset() &&
                             !updateSigningPublicKey().isEmpty();
    auto *how = new QLabel(this);
    how->setObjectName(QStringLiteral("updateInstallNote"));
    how->setWordWrap(true);
    if (!pkg) {
      how->setText(missingBuildMessage(release.versionString(), platform, arch));
    } else if (updateSigningPublicKey().isEmpty()) {
      how->setText(QStringLiteral("This build of zledger has no update-signing key, so it can't verify downloads "
                                  "and won't install them."));
    } else if (!release.checksumAsset() || !release.signatureAsset()) {
      how->setText(QStringLiteral("This release is missing its signed SHA256SUMS file, so it can't be installed "
                                  "from here."));
    } else {
#if defined(Q_OS_MACOS)
      how->setText(QStringLiteral("Install downloads %1 and checks its signature and SHA256 before replacing zledger.")
                       .arg(pkg->name.toHtmlEscaped()));
#else
      how->setText(QStringLiteral("Install downloads %1 and checks its signature and SHA256, then asks for "
                                  "administrator authorization to install it.")
                       .arg(pkg->name.toHtmlEscaped()));
#endif
    }
    layout->addWidget(how);

    auto *buttons = new QDialogButtonBox(this);
    auto *install = buttons->addButton(QStringLiteral("&Install"), QDialogButtonBox::AcceptRole);
    install->setObjectName(QStringLiteral("install"));
    install->setEnabled(installable);
    auto *later = buttons->addButton(QStringLiteral("&Later"), QDialogButtonBox::RejectRole);
    later->setObjectName(QStringLiteral("later"));
    auto *skip = buttons->addButton(QStringLiteral("&Skip This Version"), QDialogButtonBox::DestructiveRole);
    skip->setObjectName(QStringLiteral("skip"));
    layout->addWidget(buttons);
    connect(install, &QPushButton::clicked, this, [this] {
      m_choice = Install;
      done(Install);
    });
    connect(later, &QPushButton::clicked, this, [this] {
      m_choice = Later;
      reject();
    });
    connect(skip, &QPushButton::clicked, this, [this] {
      m_choice = Skip;
      done(Skip);
    });
    resize(theme::scaled(600), theme::scaled(420));
  }

  Choice choice() const { return m_choice; }

private:
  Choice m_choice = Later;
};

QString settingsPath() { return UpdateState::filePath(); }

const QString &keepMarkerName() {
  static const QString name = QStringLiteral(".zledger-keep");
  return name;
}

QString markerPath(const QString &dir) { return QDir(dir).filePath(keepMarkerName()); }

// True for anything at the marker path, including a dangling symlink. If the
// entry cannot be inspected, treat it as present so cleanup preserves the dir.
bool hasKeepMarker(const QString &dir) {
  struct stat st {};
  const QByteArray path = QFile::encodeName(markerPath(dir));
  if (::lstat(path.constData(), &st) == 0)
    return true;
  return errno != ENOENT;
}

// Returns the canonical path only for a real directory directly inside the
// canonical temp root. Never resolves an update directory through a symlink.
QString safeUpdateDir(const QString &path, const QString &canonicalRoot) {
  if (canonicalRoot.isEmpty())
    return {};
  QFileInfo info(path);
  info.setCaching(false);
  if (info.isSymLink() || info.isJunction() || !info.isDir() ||
      !info.fileName().startsWith(QStringLiteral("zledger-update-")))
    return {};
  const QString canonical = info.canonicalFilePath();
  if (canonical.isEmpty() || canonical == canonicalRoot)
    return {};
  if (QFileInfo(canonical).path() != canonicalRoot ||
      canonical != QDir(canonicalRoot).filePath(info.fileName()))
    return {};
  return canonical;
}

QFileInfoList updateDirs(const QString &canonicalRoot) {
  return QDir(canonicalRoot).entryInfoList({QStringLiteral("zledger-update-*")},
                                           QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
}

struct KeptPackage {
  SemVer version;
  QString file;
};

std::optional<KeptPackage> readKeptPackage(const QString &dir) {
  QFileInfo info(markerPath(dir));
  info.setCaching(false);
  if (info.isSymLink() || !info.isFile() || info.size() > 16384)
    return std::nullopt;
  QFile f(info.filePath());
  if (!f.open(QIODevice::ReadOnly))
    return std::nullopt;
  const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
  KeptPackage kept;
  kept.version = SemVer::parse(o.value(QStringLiteral("version")).toString());
  kept.file = o.value(QStringLiteral("file")).toString();
  if (!kept.version.valid || kept.file.isEmpty() || kept.file == QStringLiteral(".") ||
      kept.file == QStringLiteral("..") || kept.file.contains(QLatin1Char('/')) ||
      kept.file.contains(QLatin1Char('\\')))
    return std::nullopt;
  return kept;
}

} // namespace

QString UpdateChecker::defaultApiUrl() {
  return QStringLiteral("https://api.github.com/repos/sbj-ee/zledger/releases/latest");
}

UpdateChecker::UpdateChecker(QObject *parent) : QObject(parent), m_nam(new QNetworkAccessManager(this)) {
  m_url = QUrl(defaultApiUrl());
}

void UpdateChecker::check() {
  if (m_reply)
    return;
  m_reply = m_nam->get(makeRequest(m_url, "application/vnd.github+json"));
  connect(m_reply, &QNetworkReply::finished, this, &UpdateChecker::onFinished);
}

void UpdateChecker::onFinished() {
  QNetworkReply *reply = m_reply;
  m_reply = nullptr;
  if (!reply)
    return;
  reply->deleteLater();
  Result r;
  const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (reply->error() != QNetworkReply::NoError || status >= 400) {
    r.error = failureReason(reply);
    r.outcome = status == 404 ? Outcome::NoRelease : Outcome::Error;
    emit finished(r);
    return;
  }
  QString err;
  const auto info = ReleaseInfo::fromJson(reply->readAll(), &err);
  if (!info) {
    r.error = err;
    emit finished(r);
    return;
  }
  if (info->draft || info->prerelease) {
    r.outcome = Outcome::NoRelease;
    r.error = QStringLiteral("No published zledger release was found on GitHub.");
    emit finished(r);
    return;
  }
  r.outcome = Outcome::Release;
  r.release = *info;
  emit finished(r);
}

UpdateDownloader::UpdateDownloader(QObject *parent) : QObject(parent), m_nam(new QNetworkAccessManager(this)) {
  const UpdateTarget t = currentUpdateTarget();
  m_platform = t.platform;
  m_arch = t.arch;
}

UpdateDownloader::~UpdateDownloader() {
  delete m_file;
}

void UpdateDownloader::setTarget(UpdatePlatform platform, const QString &arch) {
  m_platform = platform;
  m_arch = arch;
}

void UpdateDownloader::start(const ReleaseInfo &release, const QString &dir) {
  if (m_reply)
    return;
  m_dir = dir;
  m_sumsBytes.clear();
  m_verifiedSha256.clear();
  if (updateSigningPublicKey().trimmed().isEmpty()) {
    const QString msg = QStringLiteral("This build of zledger has no update-signing key, so it can't verify "
                                       "downloads and won't install them.");
    QMetaObject::invokeMethod(this, [this, msg] { emit finished(false, QString(), msg); }, Qt::QueuedConnection);
    return;
  }
  const auto pkg = selectPackageAsset(release, m_platform, m_arch);
  if (!pkg) {
    const QString msg = missingBuildMessage(release.versionString(), m_platform, m_arch);
    QMetaObject::invokeMethod(this, [this, msg] { emit finished(false, QString(), msg); }, Qt::QueuedConnection);
    return;
  }
  const auto sums = release.checksumAsset();
  const auto sig = release.signatureAsset();
  if (!sums || !sig) {
    const QString msg = QStringLiteral("Release %1 is missing its signed SHA256SUMS file, so it can't be installed.")
                            .arg(release.tag);
    QMetaObject::invokeMethod(this, [this, msg] { emit finished(false, QString(), msg); }, Qt::QueuedConnection);
    return;
  }
  m_package = *pkg;
  m_sums = *sums;
  m_sig = *sig;
  m_stage = 1;
  fetch(m_sums, QDir(m_dir).filePath(m_sums.name));
}

void UpdateDownloader::fetch(const ReleaseAsset &asset, const QString &path) {
  delete m_file;
  m_file = new QFile(path);
  if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    fail(QStringLiteral("Couldn't write the download: %1").arg(m_file->errorString()));
    return;
  }
  m_current = asset.name;
  m_reply = m_nam->get(makeRequest(QUrl(asset.url), "application/octet-stream"));
  connect(m_reply, &QNetworkReply::readyRead, this, [this] {
    if (m_reply && m_file)
      m_file->write(m_reply->readAll());
  });
  connect(m_reply, &QNetworkReply::finished, this, &UpdateDownloader::onFinished);
}

void UpdateDownloader::fail(const QString &error) {
  m_stage = 0;
  if (m_file) {
    m_file->close();
    m_file->remove();
    delete m_file;
    m_file = nullptr;
  }
  emit finished(false, QString(), error);
}

void UpdateDownloader::onFinished() {
  QNetworkReply *reply = m_reply;
  m_reply = nullptr;
  if (!reply)
    return;
  reply->deleteLater();
  const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (reply->error() != QNetworkReply::NoError || status >= 400) {
    fail(QStringLiteral("Downloading %1 failed.").arg(m_current));
    return;
  }
  m_file->write(reply->readAll());
  m_file->close();
  auto readBack = [](const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
  };
  if (m_stage == 1) {
    m_sumsBytes = readBack(m_file->fileName());
    m_stage = 2;
    fetch(m_sig, QDir(m_dir).filePath(m_sig.name));
    return;
  }
  if (m_stage == 2) {
    QString keyError;
    const auto key = MinisignPublicKey::parse(updateSigningPublicKey(), &keyError);
    if (!key) {
      fail(QStringLiteral("The built-in update-signing key is invalid (%1), so nothing was installed.").arg(keyError));
      return;
    }
    const MinisignResult sig = verifyMinisign(m_sumsBytes, readBack(m_file->fileName()), *key);
    if (!sig.ok) {
      fail(QStringLiteral("The release's SHA256SUMS signature is not valid (%1), so nothing was installed.")
               .arg(sig.error));
      return;
    }
    m_stage = 3;
    fetch(m_package, QDir(m_dir).filePath(m_package.name));
    return;
  }
  const QString packagePath = m_file->fileName();
  const ChecksumResult check = verifyChecksum(packagePath, m_sumsBytes, m_package.name);
  if (!check.ok()) {
    fail(check.message());
    return;
  }
  delete m_file;
  m_file = nullptr;
  m_stage = 0;
  m_verifiedSha256 = check.expected;
  emit finished(true, packagePath, QString());
}

Updater::Updater(QWidget *parentWindow, QObject *parent)
    : QObject(parent), m_window(parentWindow), m_checker(new UpdateChecker(this)),
      m_downloader(new UpdateDownloader(this)) {
  m_currentVersion = QLatin1String(kVersionString);
  connect(m_checker, &UpdateChecker::finished, this, &Updater::onCheckFinished);
  connect(m_downloader, &UpdateDownloader::finished, this, &Updater::onDownloadFinished);
}

namespace {
bool g_restartPending = false;
QString g_macBundle;
QString g_macPackage;

struct MacThread {
  QPointer<QThread> thread;
  std::shared_ptr<macupdate::Control> control;
};

std::vector<MacThread> &macThreads() {
  static std::vector<MacThread> threads;
  return threads;
}

void waitForMacThreads() {
  auto threads = macThreads();
  for (const auto &t : threads) {
    {
      std::lock_guard<std::mutex> guard(t.control->mutex);
      t.control->canceled = true;
    }
  }
  for (const auto &t : threads) {
    if (t.thread) {
      t.thread->wait();
      delete t.thread.data();
    }
  }
  macThreads().clear();
}
constexpr qsizetype kMaxInstallOutput = 128 * 1024;
} // namespace

Updater::~Updater() {
  // If the ledger locks while the macOS update is being prepared, cancel it
  // before the app is replaced. The worker detaches the image and cleans up.
  if (m_macControl) {
    std::lock_guard<std::mutex> guard(m_macControl->mutex);
    m_macControl->canceled = true;
  }
  // If the ledger locks during an installation, the main window is destroyed.
  // Let the package manager finish; never kill it or remove its package midway.
  delete m_installProgress.data();
  if (m_installProcess) {
    QProcess *process = m_installProcess.data();
    disconnect(process, nullptr, this, nullptr);
    disconnect(process, nullptr, nullptr, nullptr);
    const auto dir = m_installDir;
    if (process->state() != QProcess::NotRunning) {
      process->setParent(QCoreApplication::instance());
      connect(process, &QProcess::finished, process, [process, dir] {
        if (dir)
          dir->remove();
        process->deleteLater();
      });
      connect(process, &QProcess::errorOccurred, process, [process, dir](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
          if (dir)
            dir->remove();
          process->deleteLater();
        }
      });
    } else {
      delete process;
    }
  }
}

void Updater::setLinuxInstallerForTests(PkexecFinder finder, InstallRunner runner) {
  m_findPkexec = std::move(finder);
  m_installRunner = std::move(runner);
}

void Updater::setMacInstallerForTests(const QString &bundle, macupdate::Runner runner) {
  m_macForTests = true;
  m_macBundleForTests = bundle;
  m_macRunnerForTests = std::move(runner);
}

QString Updater::macUpdatedBundle() { return g_macBundle; }
QString Updater::macKeptPackage() { return g_macPackage; }
void Updater::resetMacUpdateForTests() {
  g_macBundle.clear();
  g_macPackage.clear();
}

bool Updater::restartPending() { return g_restartPending; }
void Updater::setRestartPending(bool pending) { g_restartPending = pending; }

void Updater::setApiUrl(const QUrl &url) { m_checker->setApiUrl(url); }

void Updater::setTargetForTests(UpdatePlatform platform, const QString &arch) {
  m_platform = platform;
  m_arch = arch;
  m_targetSet = true;
  m_downloader->setTarget(platform, arch);
}

UpdateTarget Updater::effectiveTarget() const {
  if (m_targetSet)
    return UpdateTarget{m_platform, m_arch};
  return currentUpdateTarget();
}

QString Updater::tempRoot() const {
  return m_tempRootForTests.isEmpty() ? QDir::tempPath() : m_tempRootForTests;
}

// Runs at startup and before each download. Unverified leftovers are removed
// once they are at least 24 hours old. Every directory with a .zledger-keep
// marker is preserved here, regardless of age: the user still needs that
// verified package to run apt or drag the DMG. Marked packages are replaced
// only by installVerified(), after a new package has been verified and marked.
// The active download is never removed, and symlinks are never followed.
void Updater::cleanupStaleTempDirs(const QDateTime &now, const QString &tempRoot, const QString &activeDir) {
  const QString root = tempRoot.isEmpty() ? QDir::tempPath() : tempRoot;
  const QString canonicalRoot = QDir(root).canonicalPath();
  if (canonicalRoot.isEmpty())
    return;
  const QString active = activeDir.isEmpty() ? QString() : QFileInfo(activeDir).canonicalFilePath();
  constexpr qint64 kMaxAgeSeconds = 24 * 60 * 60;
  const auto entries = updateDirs(canonicalRoot);
  for (const QFileInfo &entry : entries) {
    if (entry.isSymLink() || entry.isJunction())
      continue;
    const QFileInfo info(entry.absoluteFilePath());
    const QString canonical = safeUpdateDir(entry.absoluteFilePath(), canonicalRoot);
    if (canonical.isEmpty() || (!active.isEmpty() && canonical == active))
      continue;
    if (hasKeepMarker(canonical))
      continue;
    const QDateTime modified = info.lastModified().toUTC();
    if (!modified.isValid() || modified.secsTo(now) < kMaxAgeSeconds)
      continue;
    // Recheck immediately before deleting, using the resolved path.
    const QString checked = safeUpdateDir(entry.absoluteFilePath(), canonicalRoot);
    if (checked.isEmpty() || checked != canonical || hasKeepMarker(checked))
      continue;
    // QDir::removeRecursively() removes nested symlinks themselves without
    // following them to their targets.
    QDir(checked).removeRecursively();
  }
}

// Keep the verified package after zledger quits. Only after its marker has been
// written successfully, remove earlier kept packages of the same or an older
// version. A failed or canceled download never reaches this point, so the
// previous verified package remains available.
void Updater::keepVerifiedPackage(const QString &packagePath) {
  if (!m_tmp)
    return;
  m_tmp->setAutoRemove(false);
  const QString canonicalRoot = QDir(tempRoot()).canonicalPath();
  const QString dir = safeUpdateDir(m_tmp->path(), canonicalRoot);
  if (dir.isEmpty()) {
    qWarning("zledger: could not mark the verified update package for retention");
    return;
  }
  const QString fileName = QFileInfo(packagePath).fileName();
  QJsonObject o;
  o.insert(QStringLiteral("version"), m_release.versionString());
  o.insert(QStringLiteral("file"), fileName);
  o.insert(QStringLiteral("keptAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
  const QByteArray data = QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
  QFile marker(markerPath(dir));
  // NewOnly creates the marker exclusively and does not follow an existing link.
  if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    qWarning("zledger: could not write the verified update retention marker");
    return;
  }
  const bool written = marker.write(data) == data.size() && marker.flush();
  marker.close();
  if (!written) {
    qWarning("zledger: could not write the verified update retention marker");
    return;
  }

  const auto current = readKeptPackage(dir);
  const QFileInfo package(QDir(dir).filePath(fileName));
  if (!current || package.isSymLink() || !package.isFile())
    return;

  const auto entries = updateDirs(canonicalRoot);
  for (const QFileInfo &entry : entries) {
    if (entry.isSymLink() || entry.isJunction())
      continue;
    const QString old = safeUpdateDir(entry.absoluteFilePath(), canonicalRoot);
    if (old.isEmpty() || old == dir)
      continue;
    // Leave unmarked directories, including other in-progress downloads, to
    // the normal stale-directory cleanup. Preserve unreadable markers.
    const auto previous = readKeptPackage(old);
    if (!previous || SemVer::compare(previous->version, current->version) > 0)
      continue;
    const QString checked = safeUpdateDir(entry.absoluteFilePath(), canonicalRoot);
    if (!checked.isEmpty() && checked == old)
      QDir(checked).removeRecursively();
  }
}

bool Updater::checkAtStartupEnabled() {
  QSettings s(settingsPath(), QSettings::IniFormat);
  return s.value(QStringLiteral("updates/checkOnStartup"), UpdatePolicy::kDefaultCheckAtStartup).toBool();
}

void Updater::setCheckAtStartupEnabled(bool on) {
  QDir().mkpath(QFileInfo(settingsPath()).absolutePath());
  QSettings s(settingsPath(), QSettings::IniFormat);
  s.setValue(QStringLiteral("updates/checkOnStartup"), on);
  s.sync();
}

void Updater::checkNow() { startCheck(true); }

void Updater::scheduleStartupCheck(int delayMs) {
  if (m_startupScheduled)
    return;
  m_startupScheduled = true;
  QTimer::singleShot(delayMs, this, [this] {
    cleanupStaleTempDirs(QDateTime::currentDateTimeUtc(), tempRoot(), m_tmp ? m_tmp->path() : QString());
    if (!checkAtStartupEnabled())
      return;
    const UpdateState state = UpdateState::load();
    if (!UpdatePolicy::shouldCheckAtStartup(true, state, QDateTime::currentDateTimeUtc()))
      return;
    startCheck(false);
  });
}

void Updater::startCheck(bool manual) {
  if (m_checker->isRunning() || m_installing)
    return;
  if (!g_macBundle.isEmpty()) {
    m_manual = manual;
    showMessage(QStringLiteral("Check for Updates"),
                QStringLiteral("An update was installed. Restart zledger to use the new version."));
    return;
  }
  m_manual = manual;
  m_checker->check();
}

void Updater::showMessage(const QString &title, const QString &text) {
  m_lastMessage = text;
  if (!m_manual)
    return;
  QMessageBox box(QMessageBox::Information, title, text, QMessageBox::Ok, m_window);
  theme::apply(&box);
  box.exec();
}

void Updater::onCheckFinished(const UpdateChecker::Result &result) {
  UpdateState state = UpdateState::load();
  state.lastCheck = QDateTime::currentDateTimeUtc();
  state.save();

  if (result.outcome != UpdateChecker::Outcome::Release) {
    showMessage(QStringLiteral("Check for Updates"), result.error);
    emit checkFinished(false);
    return;
  }
  m_release = result.release;
  if (!UpdatePolicy::shouldOffer(m_release, m_currentVersion, state, m_manual)) {
    if (m_manual) {
      showMessage(QStringLiteral("Check for Updates"),
                  QStringLiteral("zledger %1 is up to date.").arg(m_currentVersion));
    }
    emit checkFinished(false);
    return;
  }
  offer();
  emit checkFinished(true);
}

void Updater::offer() {
  const UpdateTarget target = effectiveTarget();
  UpdateDialog dialog(m_release, m_currentVersion, target.platform, target.arch, m_window);
  const int result = dialog.exec();
  if (dialog.choice() == UpdateDialog::Skip) {
    UpdateState state = UpdateState::load();
    state.skippedVersion = m_release.tag;
    state.save();
    return;
  }
  if (result == UpdateDialog::Install || dialog.choice() == UpdateDialog::Install)
    startDownload();
}

void Updater::startDownload() {
  if (m_installing)
    return;
  cleanupStaleTempDirs(QDateTime::currentDateTimeUtc(), tempRoot(), m_tmp ? m_tmp->path() : QString());
  m_tmp = std::make_unique<QTemporaryDir>(tempRoot() + QStringLiteral("/zledger-update-XXXXXX"));
  if (!m_tmp->isValid()) {
    showMessage(QStringLiteral("Update Not Installed"), QStringLiteral("Couldn't create a temporary folder."));
    emit downloadFinished(false, m_lastMessage);
    return;
  }
  m_downloader->start(m_release, m_tmp->path());
}

void Updater::onDownloadFinished(bool ok, const QString &packagePath, const QString &error) {
  if (!ok) {
    m_lastMessage = error;
    QMessageBox box(QMessageBox::Warning, QStringLiteral("Update Not Installed"), error, QMessageBox::Ok, m_window);
    theme::apply(&box);
    box.exec();
    emit downloadFinished(false, error);
    return;
  }
  installVerified(packagePath);
}

namespace {

class InstallProgressDialog : public QDialog {
public:
  explicit InstallProgressDialog(QWidget *parent) : QDialog(parent) {
    theme::apply(this);
    setObjectName(QStringLiteral("updateInstallProgress"));
    setWindowTitle(QStringLiteral("Installing Update"));
    setWindowModality(Qt::ApplicationModal);
    setWindowFlag(Qt::WindowCloseButtonHint, false);
    auto *layout = new QVBoxLayout(this);
    auto *label = new QLabel(QStringLiteral("Installing the update. Authorize the installation if your desktop asks "
                                            "for your password."), this);
    label->setWordWrap(true);
    layout->addWidget(label);
    auto *bar = new QProgressBar(this);
    bar->setRange(0, 0);
    bar->setTextVisible(false);
    layout->addWidget(bar);
    setMinimumWidth(theme::scaled(420));
  }
  void reject() override {} // The package manager must be allowed to finish.

protected:
  void closeEvent(QCloseEvent *event) override { event->ignore(); }
};

QLabel *plainLabel(const QString &text, const QString &name, QWidget *parent) {
  auto *label = new QLabel(text, parent);
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  return label;
}

// Copy into a fresh private directory so the file handed to the package manager
// is separate from the kept download. Never follow a symlink at the source.
QString copyToPrivateDirectory(const QString &source, const QString &expected, const QTemporaryDir &dir) {
  const QString destination = QDir(dir.path()).filePath(QFileInfo(source).fileName());
  const QByteArray srcName = QFile::encodeName(source);
  const QByteArray dstName = QFile::encodeName(destination);
  if (!dir.isValid() || ::chmod(QFile::encodeName(dir.path()).constData(), 0700) != 0)
    return QStringLiteral("Couldn't create a private folder for the update.");
  const int in = ::open(srcName.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (in < 0)
    return QStringLiteral("Couldn't read the verified update package.");
  struct stat st {};
  if (::fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(in);
    return QStringLiteral("The update package is not a regular file.");
  }
  const int out = ::open(dstName.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (out < 0) {
    ::close(in);
    return QStringLiteral("Couldn't create a private copy of the update.");
  }
  bool ok = true;
  std::array<char, 65536> buffer {};
  for (;;) {
    const ssize_t n = ::read(in, buffer.data(), buffer.size());
    if (n < 0) {
      if (errno == EINTR)
        continue;
      ok = false;
      break;
    }
    if (n == 0)
      break;
    ssize_t written = 0;
    while (written < n) {
      const ssize_t w = ::write(out, buffer.data() + written, static_cast<size_t>(n - written));
      if (w < 0 && errno == EINTR)
        continue;
      if (w <= 0) {
        ok = false;
        break;
      }
      written += w;
    }
    if (!ok)
      break;
  }
  ::close(in);
  if (::close(out) != 0)
    ok = false;
  if (!ok)
    return QStringLiteral("Couldn't copy the update into a private folder.");
  const QString actual = sha256OfFile(destination);
  if (expected.isEmpty() || actual.isEmpty() || actual != expected)
    return QStringLiteral("The update package no longer matches its signed SHA256 checksum.");
  return {};
}

} // namespace

void Updater::installVerified(const QString &packagePath) {
  const QString absolute = QFileInfo(packagePath).absoluteFilePath();
  // The installer or a manual install may need the verified package after
  // zledger quits. On macOS the user is asked to quit and reopen the app.
  keepVerifiedPackage(packagePath);
#if defined(Q_OS_MACOS)
  if (m_installRunner) {
    installLinux(absolute);
    return;
  }
  installMac(absolute);
#else
  if (m_macForTests) {
    installMac(absolute);
    return;
  }
  installLinux(absolute);
#endif
}

void Updater::showMacFallback(const QString &packagePath, const QString &reason) {
  m_installing = false;
  if (!QDesktopServices::openUrl(QUrl::fromLocalFile(packagePath))) {
    m_lastMessage = QStringLiteral("The update was verified, but the disk image couldn't be opened. Open %1 and drag "
                                   "zledger.app to Applications.")
                        .arg(packagePath);
  } else {
    m_lastMessage = QStringLiteral("zledger %1 was downloaded and verified. The disk image is open. Drag zledger.app "
                                   "to Applications, then quit and reopen zledger.")
                        .arg(m_release.tag);
  }
  if (!reason.isEmpty())
    m_lastMessage = QStringLiteral("zledger couldn't replace itself: %1\n\n%2").arg(reason, m_lastMessage);
  QMessageBox box(QMessageBox::Information, QStringLiteral("Update Ready"), m_lastMessage, QMessageBox::Ok, m_window);
  box.setObjectName(QStringLiteral("updateMacFallback"));
  box.setTextFormat(Qt::PlainText);
  theme::apply(&box);
  box.exec();
  emit downloadFinished(true, m_lastMessage);
}

void Updater::installMac(const QString &packagePath) {
  const QString bundle = m_macForTests ? m_macBundleForTests
                                       : macupdate::bundleOf(QCoreApplication::applicationFilePath());
  if (const QString why = macupdate::whyNot(bundle); !why.isEmpty()) {
    showMacFallback(packagePath, why);
    return;
  }

  auto installDir = std::make_shared<QTemporaryDir>(tempRoot() + QStringLiteral("/zledger-mac-install-XXXXXX"));
  const QString error = copyToPrivateDirectory(packagePath, m_downloader->verifiedSha256(), *installDir);
  if (!error.isEmpty()) {
    // Never open a package that couldn't be checked against its signed checksum.
    m_lastMessage = error + QStringLiteral(" Nothing was installed.");
    QMessageBox box(QMessageBox::Warning, QStringLiteral("Update Not Installed"), m_lastMessage, QMessageBox::Ok,
                    m_window);
    box.setObjectName(QStringLiteral("updateInstallError"));
    theme::apply(&box);
    box.exec();
    emit downloadFinished(false, m_lastMessage);
    return;
  }

  macupdate::Request request;
  request.dmg = QDir(installDir->path()).filePath(QFileInfo(packagePath).fileName());
  request.sha256 = m_downloader->verifiedSha256();
  request.bundle = bundle;
  request.releaseVersion = m_release.versionString();
  request.currentVersion = m_currentVersion;
  request.tempRoot = tempRoot();
  request.systemVersion = QSysInfo::productVersion();

  struct Job {
    macupdate::Result result;
    std::shared_ptr<macupdate::Control> control;
  };
  auto job = std::make_shared<Job>();
  job->control = std::make_shared<macupdate::Control>();
  m_macControl = job->control;
  const macupdate::Runner runner = m_macForTests ? m_macRunnerForTests : macupdate::Runner();

  m_installing = true;
  auto *progress = new QDialog(m_window);
  progress->setObjectName(QStringLiteral("updateInstallProgress"));
  progress->setWindowTitle(QStringLiteral("Installing Update"));
  progress->setWindowModality(Qt::ApplicationModal);
  progress->setWindowFlags((progress->windowFlags() | Qt::CustomizeWindowHint) & ~Qt::WindowCloseButtonHint);
  auto *layout = new QVBoxLayout(progress);
  layout->addWidget(plainLabel(QStringLiteral("Installing the verified update…"), QStringLiteral("macUpdateProgress"),
                               progress));
  auto *bar = new QProgressBar(progress);
  bar->setRange(0, 0);
  bar->setTextVisible(false);
  layout->addWidget(bar);
  theme::apply(progress);
  m_installProgress = progress;
  progress->show();

  static bool quitHook = false;
  if (!quitHook) {
    quitHook = true;
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, QCoreApplication::instance(),
                     [] { waitForMacThreads(); });
  }

  QThread *thread = QThread::create([job, request, runner, installDir] {
    try {
      job->result = macupdate::install(request, runner, {}, job->control);
    } catch (const std::exception &e) {
      job->result.error = QString::fromLocal8Bit(e.what());
    } catch (...) {
      job->result.error = QStringLiteral("The update stopped unexpectedly.");
    }
  });
  thread->setParent(QCoreApplication::instance());
  macThreads().push_back({thread, job->control});
  QPointer<Updater> guard(this);
  QPointer<QThread> threadGuard(thread);
  connect(thread, &QThread::finished, QCoreApplication::instance(), [guard, threadGuard, job, packagePath, bundle] {
    if (threadGuard)
      threadGuard->wait();
    auto &threads = macThreads();
    for (auto it = threads.begin(); it != threads.end(); ++it) {
      if (it->thread == threadGuard) {
        threads.erase(it);
        break;
      }
    }
    if (threadGuard)
      threadGuard->deleteLater();
    if (job->result.installed) {
      g_macBundle = bundle;
      g_macPackage = packagePath;
    }
    if (guard) {
      QTimer::singleShot(0, guard, [guard, job, packagePath] {
        if (guard)
          guard->finishMacInstall(packagePath, job->result);
      });
    }
  });
  thread->start();
}

void Updater::finishMacInstall(const QString &packagePath, const macupdate::Result &result) {
  delete m_installProgress.data();
  m_macControl.reset();
  m_installing = false;
  if (result.packageChanged) {
    m_lastMessage = result.error + QStringLiteral(" Nothing was installed.");
    QMessageBox box(QMessageBox::Warning, QStringLiteral("Update Not Installed"), m_lastMessage, QMessageBox::Ok,
                    m_window);
    box.setObjectName(QStringLiteral("updateInstallError"));
    theme::apply(&box);
    box.exec();
    emit downloadFinished(false, m_lastMessage);
    return;
  }
  if (!result.installed) {
    showMacFallback(packagePath, result.error);
    return;
  }
  offerMacRestart();
}

void Updater::offerMacRestart() {
  m_lastMessage =
      QStringLiteral("zledger %1 was installed. Restart zledger to use the new version.").arg(m_release.tag);
  m_installing = true;
  QPointer<Updater> guard(this);
  QPointer<QMessageBox> box(new QMessageBox(QMessageBox::Information, QStringLiteral("Update Installed"),
                                           m_lastMessage, QMessageBox::NoButton, m_window));
  box->setObjectName(QStringLiteral("updateRestartDialog"));
  box->setWindowModality(Qt::ApplicationModal);
  QPushButton *restart = box->addButton(QStringLiteral("Restart Now"), QMessageBox::AcceptRole);
  restart->setObjectName(QStringLiteral("restartNow"));
  QPushButton *later = box->addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
  later->setObjectName(QStringLiteral("restartLater"));
  box->setDefaultButton(restart);
  box->setEscapeButton(later);
  theme::apply(box);
  box->exec();
  const bool restartNow = box && box->clickedButton() == restart;
  delete box.data();
  if (!guard)
    return;
  m_installing = false;
  emit downloadFinished(true, m_lastMessage);
  if (guard && restartNow) {
    // macOS may refuse to quit while a dialog is still closing.
    QTimer::singleShot(0, guard, [guard] {
      if (guard)
        emit guard->restartRequested();
    });
  }
}

void Updater::installLinux(const QString &packagePath) {
  m_installPackage = packagePath;
  const QString pkexec = m_findPkexec ? m_findPkexec() : QStandardPaths::findExecutable(QStringLiteral("pkexec"));
  if (pkexec.isEmpty()) {
    m_installing = true;
    showLinuxFallback(linuxupdate::Status::PkexecMissing, packagePath);
    return;
  }

  // Root can read this 0700 directory. apt's unprivileged _apt user cannot, so
  // apt prints a harmless notice that the download is performed unsandboxed as
  // root. Keep the directory private rather than widening its permissions.
  m_installDir = std::make_shared<QTemporaryDir>(tempRoot() + QStringLiteral("/zledger-update-install-XXXXXX"));
  const QString error = copyToPrivateDirectory(packagePath, m_downloader->verifiedSha256(), *m_installDir);
  if (!error.isEmpty()) {
    m_installDir.reset();
    m_lastMessage = error + QStringLiteral(" Nothing was installed.");
    QMessageBox box(QMessageBox::Warning, QStringLiteral("Update Not Installed"), m_lastMessage, QMessageBox::Ok,
                    m_window);
    box.setObjectName(QStringLiteral("updateInstallError"));
    theme::apply(&box);
    box.exec();
    emit downloadFinished(false, m_lastMessage);
    return;
  }

  const QString copy = QDir(m_installDir->path()).filePath(QFileInfo(packagePath).fileName());
  const linuxupdate::Command command = linuxupdate::installCommand(pkexec, copy);
  m_installing = true;
  m_installProgress = new InstallProgressDialog(m_window);
  m_installProgress->show();

  QPointer<Updater> guard(this);
  auto completed = std::make_shared<bool>(false);
  InstallDone done = [guard, completed](const linuxupdate::Result &result) {
    if (!guard || *completed)
      return;
    *completed = true;
    // Return to the event loop before showing dialogs, so the process signal
    // handler and the fake runner finish first.
    QTimer::singleShot(0, guard, [guard, result] {
      if (guard)
        guard->finishLinuxInstall(result);
    });
  };
  if (m_installRunner)
    m_installRunner(command, done);
  else
    runLinuxInstaller(command, done);
}

void Updater::runLinuxInstaller(const linuxupdate::Command &command, InstallDone done) {
  auto *process = new QProcess(this);
  m_installProcess = process;
  process->setProcessChannelMode(QProcess::MergedChannels);
  process->setProgram(command.program);
  process->setArguments(command.arguments);
  auto output = std::make_shared<QByteArray>();
  const auto collect = [process, output] {
    output->append(process->readAll());
    if (output->size() > kMaxInstallOutput)
      output->remove(0, output->size() - kMaxInstallOutput);
  };
  connect(process, &QProcess::readyReadStandardOutput, this, collect);
  connect(process, &QProcess::finished, this, [collect, output, done](int code, QProcess::ExitStatus status) {
    collect();
    linuxupdate::Result result;
    result.exitCode = code;
    result.crashed = status == QProcess::CrashExit;
    result.output = QString::fromLocal8Bit(*output);
    done(result);
  });
  connect(process, &QProcess::errorOccurred, this, [process, output, done](QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart)
      return;
    linuxupdate::Result result;
    result.failedToStart = true;
    result.output = process->errorString();
    if (!output->isEmpty())
      result.output += QLatin1Char('\n') + QString::fromLocal8Bit(*output);
    done(result);
  });
  process->start();
  process->closeWriteChannel();
}

void Updater::showLinuxFallback(linuxupdate::Status status, const QString &packagePath,
                                const linuxupdate::Result &result) {
  const linuxupdate::Fallback f = linuxupdate::fallback(status, packagePath, result);
  m_lastMessage = f.text;
  QPointer<Updater> guard(this);
  QPointer<QDialog> dialog(new QDialog(m_window));
  theme::apply(dialog);
  dialog->setObjectName(QStringLiteral("updateFallbackDialog"));
  dialog->setWindowTitle(QStringLiteral("Update Not Installed"));
  dialog->setWindowModality(Qt::ApplicationModal);
  auto *layout = new QVBoxLayout(dialog);

  QString reason = f.text.section(QStringLiteral("\n\nTo install the verified package"), 0, 0);
  layout->addWidget(plainLabel(reason, QStringLiteral("updateFallbackReason"), dialog));
  layout->addWidget(plainLabel(QStringLiteral("To install the verified package, open its folder in a terminal and run:"),
                               QStringLiteral("updateFallbackInstructions"), dialog));
  layout->addWidget(plainLabel(f.command, QStringLiteral("updateFallbackCommand"), dialog));
  layout->addWidget(plainLabel(QStringLiteral("Package file:"), QStringLiteral("updateFallbackFileLabel"), dialog));
  layout->addWidget(plainLabel(f.path, QStringLiteral("updateFallbackPath"), dialog));

  if (!f.details.isEmpty()) {
    auto *details = new QPlainTextEdit(f.details, dialog);
    details->setObjectName(QStringLiteral("updateFallbackDetails"));
    details->setReadOnly(true);
    details->hide();
    auto *toggle = new QPushButton(QStringLiteral("Show &Details"), dialog);
    toggle->setObjectName(QStringLiteral("updateFallbackShowDetails"));
    toggle->setCheckable(true);
    layout->addWidget(toggle);
    layout->addWidget(details);
    QDialog *d = dialog;
    connect(toggle, &QPushButton::toggled, d, [d, details, toggle](bool on) {
      details->setVisible(on);
      toggle->setText(on ? QStringLiteral("Hide &Details") : QStringLiteral("Show &Details"));
      d->adjustSize();
    });
  }

  auto *buttons = new QDialogButtonBox(dialog);
  auto *copyCommand = buttons->addButton(QStringLiteral("Copy &Command"), QDialogButtonBox::ActionRole);
  copyCommand->setObjectName(QStringLiteral("copyUpdateCommand"));
  auto *copyPath = buttons->addButton(QStringLiteral("Copy &Path"), QDialogButtonBox::ActionRole);
  copyPath->setObjectName(QStringLiteral("copyUpdatePath"));
  auto *openFolder = buttons->addButton(QStringLiteral("&Open Folder"), QDialogButtonBox::ActionRole);
  openFolder->setObjectName(QStringLiteral("openUpdateFolder"));
  auto *close = buttons->addButton(QDialogButtonBox::Close);
  close->setObjectName(QStringLiteral("closeUpdateFallback"));
  layout->addWidget(buttons);

  connect(copyCommand, &QPushButton::clicked, dialog, [f] { QGuiApplication::clipboard()->setText(f.command); });
  connect(copyPath, &QPushButton::clicked, dialog, [f] { QGuiApplication::clipboard()->setText(f.path); });
  QDialog *d = dialog;
  connect(openFolder, &QPushButton::clicked, dialog, [f, d] {
    // Reveal only the containing folder, never the package itself.
    const QFileInfo folder(f.folder);
    if (folder.isDir() && folder.absoluteFilePath() != f.path &&
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder.absoluteFilePath())))
      return;
    QMessageBox::warning(d, QStringLiteral("Open Folder"),
                         QStringLiteral("Couldn't open the folder %1.").arg(f.folder));
  });
  connect(close, &QPushButton::clicked, dialog, &QDialog::accept);
  dialog->setMinimumWidth(theme::scaled(560));
  dialog->exec();
  delete dialog.data();
  if (!guard)
    return;
  m_installing = false;
  emit downloadFinished(true, m_lastMessage);
}

void Updater::finishLinuxInstall(const linuxupdate::Result &result) {
  delete m_installProgress.data();
  if (m_installProcess) {
    m_installProcess->deleteLater();
    m_installProcess.clear();
  }
  m_installDir.reset();
  const linuxupdate::Status status = linuxupdate::mapResult(result);
  if (status != linuxupdate::Status::Installed) {
    showLinuxFallback(status, m_installPackage, result);
    return;
  }

  m_lastMessage = QStringLiteral("zledger %1 was installed. Restart zledger to use the new version.").arg(m_release.tag);
  QPointer<Updater> guard(this);
  QPointer<QMessageBox> box(new QMessageBox(QMessageBox::Information, QStringLiteral("Update Installed"), m_lastMessage,
                                           QMessageBox::NoButton, m_window));
  box->setObjectName(QStringLiteral("updateRestartDialog"));
  box->setWindowModality(Qt::ApplicationModal);
  QPushButton *restart = box->addButton(QStringLiteral("Restart Now"), QMessageBox::AcceptRole);
  restart->setObjectName(QStringLiteral("restartNow"));
  QPushButton *later = box->addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
  later->setObjectName(QStringLiteral("restartLater"));
  box->setDefaultButton(restart);
  box->setEscapeButton(later);
  theme::apply(box);
  box->exec();
  const bool restartNow = box && box->clickedButton() == restart;
  delete box.data();
  if (!guard)
    return;
  m_installing = false;
  emit downloadFinished(true, m_lastMessage);
  if (guard && restartNow)
    emit restartRequested();
}

} // namespace zledger
