#pragma once

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace zledger {
namespace linuxupdate {

struct Command {
  QString program;
  QStringList arguments;
};

struct Result {
  int exitCode = -1;
  bool crashed = false;
  bool failedToStart = false;
  QString output;
};

enum class Status { Installed, Canceled, NotAuthorized, Failed, PkexecMissing };

struct Fallback {
  QString text;
  QString command;
  QString path;
  QString folder;
  QString details;
};

inline Command installCommand(const QString &pkexec, const QString &packagePath) {
  return Command{pkexec,
                 {QStringLiteral("/usr/bin/apt-get"), QStringLiteral("install"), QStringLiteral("-y"),
                  QDir::cleanPath(QFileInfo(packagePath).absoluteFilePath())}};
}

inline Status mapResult(const Result &result) {
  if (result.crashed || result.failedToStart)
    return Status::Failed;
  switch (result.exitCode) {
  case 0:
    return Status::Installed;
  case 126: // pkexec: authorization could not be obtained / dialog dismissed
    return Status::Canceled;
  case 127: // pkexec: not authorized
    return Status::NotAuthorized;
  default:
    return Status::Failed;
  }
}

inline QString shellQuote(const QString &value) {
  static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9._+:~/-]+$"));
  if (safe.match(value).hasMatch())
    return value;
  QString quoted = value;
  quoted.replace(QStringLiteral("'"), QStringLiteral("'\\''"));
  return QChar(39) + quoted + QChar(39);
}

// The downloaded asset name carries the architecture chosen by
// selectPackageAsset(), so the manual command always uses the real file name.
inline QString manualCommand(const QString &packagePath) {
  return QStringLiteral("sudo apt install ") +
         shellQuote(QStringLiteral("./") + QFileInfo(packagePath).fileName());
}

inline Fallback fallback(Status status, const QString &packagePath, const Result &result = Result()) {
  Fallback f;
  f.path = QFileInfo(packagePath).absoluteFilePath();
  f.folder = QFileInfo(f.path).absolutePath();
  f.command = manualCommand(f.path);
  QString reason;
  switch (status) {
  case Status::Canceled:
    reason = QStringLiteral("The authorization was canceled, so the update was not installed.");
    break;
  case Status::NotAuthorized:
    reason = QStringLiteral("Authorization was not granted, so the update was not installed.");
    break;
  case Status::PkexecMissing:
    reason = QStringLiteral("pkexec is not available, so zledger can't install the update itself.");
    break;
  case Status::Failed:
  case Status::Installed:
    reason = QStringLiteral("The update could not be installed automatically.");
    if (result.failedToStart)
      f.details = QStringLiteral("The installer could not be started.");
    else if (result.crashed)
      f.details = QStringLiteral("The installer stopped unexpectedly.");
    else
      f.details = QStringLiteral("The installer exited with code %1.").arg(result.exitCode);
    if (!result.output.trimmed().isEmpty())
      f.details += QStringLiteral("\n\n") + result.output.trimmed();
    break;
  }
  f.text = reason + QStringLiteral("\n\nTo install the verified package, open its folder in a terminal and run:\n") +
           f.command + QStringLiteral("\n\nPackage file:\n") + f.path;
  return f;
}

inline QString installedBinary() { return QStringLiteral("/usr/bin/zledger"); }

} // namespace linuxupdate
} // namespace zledger
