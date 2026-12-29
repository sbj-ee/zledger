#include "Updater.hpp"

#include "Minisign.hpp"
#include "Theme.hpp"

#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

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
      how->setText(QStringLiteral("Install downloads %1 and checks its signature and SHA256 before opening it.")
                       .arg(pkg->name.toHtmlEscaped()));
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
  emit finished(true, packagePath, QString());
}

Updater::Updater(QWidget *parentWindow, QObject *parent)
    : QObject(parent), m_window(parentWindow), m_checker(new UpdateChecker(this)),
      m_downloader(new UpdateDownloader(this)) {
  m_currentVersion = QLatin1String(kVersionString);
  connect(m_checker, &UpdateChecker::finished, this, &Updater::onCheckFinished);
  connect(m_downloader, &UpdateDownloader::finished, this, &Updater::onDownloadFinished);
}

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

void Updater::cleanupStaleTempDirs(const QDateTime &now, const QString &tempRoot, const QString &activeDir) {
  const QString root = tempRoot.isEmpty() ? QDir::tempPath() : tempRoot;
  const QString active = activeDir.isEmpty() ? QString() : QFileInfo(activeDir).canonicalFilePath();
  QDir dir(root);
  const auto entries = dir.entryInfoList({QStringLiteral("zledger-update-*")}, QDir::Dirs | QDir::NoDotAndDotDot);
  constexpr qint64 kMaxAgeSeconds = 24 * 60 * 60;
  for (const QFileInfo &info : entries) {
    if (!active.isEmpty() && info.canonicalFilePath() == active)
      continue;
    const QDateTime modified = info.lastModified().toUTC();
    if (modified.isValid() && modified.secsTo(now) >= kMaxAgeSeconds)
      QDir(info.absoluteFilePath()).removeRecursively();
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
    cleanupStaleTempDirs(QDateTime::currentDateTimeUtc(), QString(), m_tmp ? m_tmp->path() : QString());
    if (!checkAtStartupEnabled())
      return;
    const UpdateState state = UpdateState::load();
    if (!UpdatePolicy::shouldCheckAtStartup(true, state, QDateTime::currentDateTimeUtc()))
      return;
    startCheck(false);
  });
}

void Updater::startCheck(bool manual) {
  if (m_checker->isRunning())
    return;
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
  cleanupStaleTempDirs(QDateTime::currentDateTimeUtc(), QString(), m_tmp ? m_tmp->path() : QString());
  m_tmp = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/zledger-update-XXXXXX"));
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

void Updater::installVerified(const QString &packagePath) {
  const QString absolute = QFileInfo(packagePath).absoluteFilePath();
  // The installer or a manual install may need the verified package after
  // zledger quits. On macOS the user is asked to quit and reopen the app.
  if (m_tmp)
    m_tmp->setAutoRemove(false);
#if defined(Q_OS_MACOS)
  if (!QDesktopServices::openUrl(QUrl::fromLocalFile(absolute))) {
    m_lastMessage = QStringLiteral("The update was verified, but the disk image couldn't be opened. Open %1 and drag "
                                   "zledger.app to Applications.")
                        .arg(absolute);
  } else {
    m_lastMessage = QStringLiteral("zledger %1 was downloaded and verified. The disk image is open. Drag zledger.app "
                                   "to Applications, then quit and reopen zledger.")
                        .arg(m_release.tag);
  }
#else
  const QString command = QStringLiteral("sudo apt install %1").arg(absolute);
  if (!QDesktopServices::openUrl(QUrl::fromLocalFile(absolute))) {
    m_lastMessage = QStringLiteral("zledger %1 was downloaded and verified. Install it with:\n%2")
                        .arg(m_release.tag, command);
  } else {
    m_lastMessage = QStringLiteral("zledger %1 was downloaded and verified, and the package was opened with the "
                                   "system installer. If it did not install, run:\n%2")
                        .arg(m_release.tag, command);
  }
#endif
  QMessageBox box(QMessageBox::Information, QStringLiteral("Update Ready"), m_lastMessage, QMessageBox::Ok, m_window);
  theme::apply(&box);
  box.exec();
  emit downloadFinished(true, m_lastMessage);
}

} // namespace zledger
