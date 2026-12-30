#pragma once

#include "Backup.hpp"

#include <QString>
#include <QUrl>

#include <functional>

class QWidget;
class QDialog;
class QLabel;

namespace zledger {

// Warning label in the Ledger A style, shared by Settings and Restore.

QLabel *makeBackupWarning(QWidget *parent);

// Account > Restore from Backup…: pick a file, enter that backup's password,
// review the summary, confirm. Returns true if the live ledger was replaced.
QDialog *makeRestoreConfirmDialog(QWidget *parent, const Backup::Summary &summary);
bool runRestoreDialog(QWidget *parent, Database &db, QString *message = nullptr);

using BackupFolderOpener = std::function<bool(const QUrl &)>;

// Result dialogs for Account > Back Up Now. The opener receives only the
// folder that contains the backup, never the backup file itself.
QDialog *makeBackupSavedDialog(QWidget *parent, const QString &path, const QDateTime &written,
                               BackupFolderOpener opener = {});
QDialog *makeBackupFailedDialog(QWidget *parent, const QString &error);

// Escapes text only when a tooltip would otherwise interpret it as rich text.
QString backupToolTip(const QString &text);

} // namespace zledger
