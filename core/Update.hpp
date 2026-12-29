#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace zledger {

// Semantic version: MAJOR.MINOR.PATCH[-PRERELEASE][+BUILD]. A leading v is
// allowed. A prerelease sorts before the matching release.
struct SemVer {
  int major = 0;
  int minor = 0;
  int patch = 0;
  QStringList prerelease;
  bool valid = false;

  static SemVer parse(const QString &text);
  QString toString() const;
  static int compare(const SemVer &a, const SemVer &b);
};

bool isNewerVersion(const QString &candidate, const QString &current);

struct ReleaseAsset {
  QString name;
  QString url;
  qint64 size = 0;
  bool isValid() const { return !name.isEmpty() && !url.isEmpty(); }
};

struct ReleaseInfo {
  QString tag;
  SemVer version;
  QString name;
  QString notes;
  QString htmlUrl;
  QDateTime publishedAt;
  bool draft = false;
  bool prerelease = false;
  QList<ReleaseAsset> assets;

  static std::optional<ReleaseInfo> fromJson(const QByteArray &json, QString *error = nullptr);
  std::optional<ReleaseAsset> checksumAsset() const;
  std::optional<ReleaseAsset> signatureAsset() const;
  QString versionString() const { return version.toString(); }
};

enum class UpdatePlatform { Linux, MacOS, Other };

struct UpdateTarget {
  UpdatePlatform platform = UpdatePlatform::Other;
  QString arch;
};

// The machine this build is running on.
UpdateTarget currentUpdateTarget();

// Package file name for a version on a platform and CPU architecture.
// Empty when zledger has no build for that combination.
//   Linux amd64/x86_64: zledger_<version>_amd64.deb
//   macOS arm64/aarch64: zledger-<version>-Darwin.dmg
//   macOS x86_64: zledger-<version>-Darwin-x86_64.dmg
QString packageAssetName(const QString &version, UpdatePlatform platform, const QString &arch);

// Shared by the app and the tests. nullopt when the name is unsupported or
// the release does not contain that file.
std::optional<ReleaseAsset> selectPackageAsset(const ReleaseInfo &release, UpdatePlatform platform,
                                               const QString &arch);

// "Linux amd64", "macOS arm64", "macOS x86_64", or the raw platform/arch.
QString platformArchLabel(UpdatePlatform platform, const QString &arch);

// "zledger vX.Y.Z has no build for <platform/arch>."
QString missingBuildMessage(const QString &version, UpdatePlatform platform, const QString &arch);

// The three package names a release must publish, for one version.
QStringList expectedReleasePackages(const QString &version);

struct ChecksumResult {
  enum class Status { Ok, Mismatch, NotListed, BadFile, Unreadable };
  Status status = Status::Unreadable;
  QString expected;
  QString actual;
  QString message() const;
  bool ok() const { return status == Status::Ok; }
};

QString checksumFor(const QByteArray &sha256sums, const QString &fileName);
QString sha256OfFile(const QString &path);
ChecksumResult verifyChecksum(const QString &filePath, const QByteArray &sha256sums, const QString &fileName);

bool isTrustedReleasePageUrl(const QString &url);

// Minisign public key embedded at build time. Empty means this build has no
// key, and the updater refuses to install.
QString updateSigningPublicKey();
void setUpdateSigningPublicKeyForTests(const QString &base64);

struct UpdateState {
  QDateTime lastCheck;
  QString skippedVersion;
  static QString filePath();
  static UpdateState load();
  void save() const;
};

struct UpdatePolicy {
  static constexpr qint64 kMinSecondsBetweenChecks = 24 * 60 * 60;
  // zwriter checks at startup by default. zledger matches that.
  static constexpr bool kDefaultCheckAtStartup = true;
  static bool shouldCheckAtStartup(bool enabled, const UpdateState &state, const QDateTime &now);
  static bool shouldOffer(const ReleaseInfo &release, const QString &currentVersion, const UpdateState &state,
                          bool manual);
};

} // namespace zledger
