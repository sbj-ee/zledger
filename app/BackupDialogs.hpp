#pragma once

#include "Backup.hpp"

#include <QString>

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

} // namespace zledger
