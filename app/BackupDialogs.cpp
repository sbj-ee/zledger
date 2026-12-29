#include "BackupDialogs.hpp"

#include "Money.hpp"
#include "Theme.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimeZone>
#include <QVBoxLayout>

namespace zledger {

QLabel *makeBackupWarning(QWidget *parent) {
  auto *warning = new QLabel(Backup::passwordWarning(), parent);
  warning->setObjectName(QStringLiteral("backupPasswordWarning"));
  warning->setWordWrap(true);
  warning->setTextFormat(Qt::PlainText);
  return warning;
}

namespace {

QString localText(const QDateTime &utc) {
  return utc.toLocalTime().toString(QStringLiteral("MMM d, yyyy h:mm AP"));
}

} // namespace

QDialog *makeRestoreConfirmDialog(QWidget *parent, const Backup::Summary &summary) {
  auto *confirm = new QDialog(parent);
  confirm->setObjectName(QStringLiteral("restoreConfirmDialog"));
  confirm->setWindowTitle(QStringLiteral("Restore from Backup"));
  theme::apply(confirm);
  auto *layout = new QVBoxLayout(confirm);
  auto *intro = new QLabel(QStringLiteral("Review this backup before restoring it."), confirm);
  layout->addWidget(intro);
  auto *details = new QFormLayout;
  auto addRow = [&](const QString &label, const QString &value, const char *name) {
    auto *v = new QLabel(value, confirm);
    v->setObjectName(QLatin1String(name));
    v->setTextInteractionFlags(Qt::TextSelectableByMouse);
    details->addRow(label, v);
  };
  addRow(QStringLiteral("Created:"), localText(summary.header.createdUtc), "restoreCreated");
  addRow(QStringLiteral("Made by:"), QStringLiteral("zledger %1").arg(summary.header.appVersion), "restoreAppVersion");
  addRow(QStringLiteral("Schema version:"),
         summary.migrated ? QStringLiteral("%1 (will be updated to %2)")
                                .arg(summary.header.schemaVersion)
                                .arg(Database::kSchemaVersion)
                          : QString::number(summary.header.schemaVersion),
         "restoreSchema");
  addRow(QStringLiteral("Accounts:"), QString::number(summary.accounts), "restoreAccounts");
  addRow(QStringLiteral("Entries:"), QString::number(summary.entries), "restoreEntries");
  addRow(QStringLiteral("Grand total:"),
         formatCents(summary.grandTotal) + (summary.incomplete ? QStringLiteral(" (some prices unknown)") : QString()),
         "restoreTotal");
  layout->addLayout(details);
  auto *replace = new QLabel(
      QStringLiteral("Restoring replaces the ledger that is open now. Before anything is replaced, zledger saves an "
                     "encrypted safety copy of the current ledger next to it. Afterwards, zledger reopens with the "
                     "restored ledger and this backup's password."),
      confirm);
  replace->setObjectName(QStringLiteral("restoreReplaceNote"));
  replace->setWordWrap(true);
  layout->addWidget(replace);
  layout->addWidget(makeBackupWarning(confirm));
  auto *buttons = new QDialogButtonBox(confirm);
  auto *restoreButton = buttons->addButton(QStringLiteral("&Restore"), QDialogButtonBox::AcceptRole);
  restoreButton->setObjectName(QStringLiteral("restoreConfirmButton"));
  restoreButton->setAutoDefault(false);
  auto *cancel = buttons->addButton(QDialogButtonBox::Cancel);
  cancel->setDefault(true);
  cancel->setAutoDefault(true);
  layout->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::accepted, confirm, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, confirm, &QDialog::reject);
  confirm->setMinimumWidth(theme::scaled(500));
  confirm->adjustSize();
  for (QLabel *label : confirm->findChildren<QLabel *>()) {
    if (label->wordWrap() && label->width() > 0)
      label->setMinimumHeight(label->heightForWidth(label->width()));
  }
  return confirm;
}

bool runRestoreDialog(QWidget *parent, Database &db, QString *message) {
  const QString path = QFileDialog::getOpenFileName(
      parent, QStringLiteral("Restore from Backup"), QString(),
      QStringLiteral("zledger backups (*.zledger-backup);;All files (*)"));
  if (path.isEmpty())
    return false;

  // Password of that backup, which may differ from the current one.
  QDialog pw(parent);
  pw.setObjectName(QStringLiteral("restorePasswordDialog"));
  pw.setWindowTitle(QStringLiteral("Restore from Backup"));
  theme::apply(&pw);
  auto *pwLayout = new QVBoxLayout(&pw);
  auto *fileLabel = new QLabel(QStringLiteral("Backup: %1").arg(path), &pw);
  fileLabel->setWordWrap(true);
  pwLayout->addWidget(fileLabel);
  auto *form = new QFormLayout;
  auto *password = new QLineEdit(&pw);
  password->setObjectName(QStringLiteral("restorePassword"));
  password->setEchoMode(QLineEdit::Password);
  form->addRow(QStringLiteral("&Password for this backup:"), password);
  pwLayout->addLayout(form);
  pwLayout->addWidget(makeBackupWarning(&pw));
  auto *pwError = new QLabel(&pw);
  pwError->setObjectName(QStringLiteral("restoreError"));
  pwError->setWordWrap(true);
  pwError->hide();
  pwLayout->addWidget(pwError);
  auto *pwButtons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &pw);
  pwButtons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Open Backup"));
  pwLayout->addWidget(pwButtons);
  QObject::connect(pwButtons, &QDialogButtonBox::rejected, &pw, &QDialog::reject);

  Backup::Opened opened;
  Backup::Summary summary;
  QObject::connect(pwButtons, &QDialogButtonBox::accepted, &pw, [&] {
    opened.wipe();
    opened = Backup::openBackup(path, password->text());
    QString error;
    if (opened.reason != Backup::Reason::Ok || !Backup::summarize(opened, &summary, &error)) {
      pwError->setText(opened.reason != Backup::Reason::Ok ? opened.error : error);
      pwError->show();
      password->selectAll();
      password->setFocus();
      return;
    }
    pw.accept();
  });
  pw.setMinimumWidth(theme::scaled(480));
  const int pwResult = pw.exec();
  QString entered = password->text();
  password->clear();
  if (pwResult != QDialog::Accepted) {
    opened.wipe();
    entered.fill(QLatin1Char('\0'));
    return false;
  }

  QDialog *confirm = makeRestoreConfirmDialog(parent, summary);
  const bool accepted = confirm->exec() == QDialog::Accepted;
  confirm->deleteLater();
  if (!accepted) {
    opened.wipe();
    entered.fill(QLatin1Char('\0'));
    return false;
  }
  const auto result = Backup::restore(db, opened, entered, QDateTime::currentDateTime());
  entered.fill(QLatin1Char('\0'));
  opened.wipe();
  if (message) {
    *message = result.ok ? QStringLiteral("The backup was restored. The previous ledger was saved as %1.")
                               .arg(result.safetyCopyPath)
                         : result.error;
  }
  return result.ok;
}

} // namespace zledger
