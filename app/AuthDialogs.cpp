#include "AuthDialogs.hpp"
#include "Theme.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace zledger {

SetupDialog::SetupDialog(AuthManager &auth, QWidget *parent) : QDialog(parent), m_auth(auth) {
  theme::apply(this);
  setMinimumWidth(420);
  setWindowTitle(QStringLiteral("zledger — Set Up"));
  setModal(true);
  auto *layout = new QVBoxLayout(this);
  auto *intro = new QLabel(QStringLiteral("Welcome to zledger. Choose a password to protect your ledger.\n"
                                          "You will need it every time zledger starts. "
                                          "There is no way to recover the ledger if you forget the password."),
                           this);
  intro->setObjectName(QStringLiteral("setupIntro"));
  intro->setWordWrap(true);
  layout->addWidget(intro);

  auto *form = new QFormLayout;
  m_password = new QLineEdit(this);
  m_password->setEchoMode(QLineEdit::Password);
  m_password->setObjectName(QStringLiteral("setupPassword"));
  m_confirm = new QLineEdit(this);
  m_confirm->setEchoMode(QLineEdit::Password);
  m_confirm->setObjectName(QStringLiteral("setupConfirm"));
  form->addRow(QStringLiteral("Password:"), m_password);
  form->addRow(QStringLiteral("Confirm:"), m_confirm);
  layout->addLayout(form);

  m_message = new QLabel(QStringLiteral("At least %1 characters.").arg(PasswordHasher::kMinPasswordLength), this);
  m_message->setObjectName(QStringLiteral("setupMessage"));
  layout->addWidget(m_message);

  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Create"));
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, this, &SetupDialog::submit);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SetupDialog::submit() {
  if (m_password->text() != m_confirm->text()) {
    m_message->setText(QStringLiteral("The passwords do not match."));
    return;
  }
  QString error;
  if (!m_auth.setUp(m_password->text(), &error)) {
    m_message->setText(error);
    return;
  }
  m_password->clear();
  m_confirm->clear();
  accept();
}

LoginDialog::LoginDialog(AuthManager &auth, QWidget *parent) : QDialog(parent), m_auth(auth) {
  theme::apply(this);
  setMinimumWidth(420);
  setWindowTitle(QStringLiteral("zledger — Sign In"));
  setModal(true);
  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  m_password = new QLineEdit(this);
  m_password->setEchoMode(QLineEdit::Password);
  m_password->setObjectName(QStringLiteral("loginPassword"));
  form->addRow(QStringLiteral("Password:"), m_password);
  m_totp = new QLineEdit(this);
  m_totp->setObjectName(QStringLiteral("loginTotp"));
  m_totp->setMaxLength(7);
  m_totpLabel = new QLabel(QStringLiteral("Authenticator code:"), this);
  form->addRow(m_totpLabel, m_totp);
  const bool totp = m_auth.totpEnabled();
  m_totp->setVisible(totp);
  m_totpLabel->setVisible(totp);
  layout->addLayout(form);

  m_message = new QLabel(this);
  m_message->setObjectName(QStringLiteral("loginMessage"));
  layout->addWidget(m_message);

  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  m_unlock = buttons->button(QDialogButtonBox::Ok);
  m_unlock->setText(QStringLiteral("Unlock"));
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, this, &LoginDialog::submit);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  m_lockTimer = new QTimer(this);
  m_lockTimer->setInterval(1000);
  connect(m_lockTimer, &QTimer::timeout, this, &LoginDialog::updateLockState);
  m_lockTimer->start();
  updateLockState();
}

void LoginDialog::updateLockState() {
  const qint64 now = QDateTime::currentSecsSinceEpoch();
  const qint64 until = m_auth.lockedUntil();
  if (now < until) {
    m_unlock->setEnabled(false);
    m_message->setText(QStringLiteral("Too many failed attempts. Try again in %1 s.").arg(until - now));
  } else if (!m_unlock->isEnabled()) {
    m_unlock->setEnabled(true);
    m_message->clear();
  }
}

void LoginDialog::submit() {
  const qint64 now = QDateTime::currentSecsSinceEpoch();
  const auto result = m_auth.signIn(m_password->text(), m_totp->text(), now);
  switch (result) {
  case SignInResult::Ok:
    m_password->clear();
    m_totp->clear();
    accept();
    return;
  case SignInResult::TotpRequired:
    m_totp->setVisible(true);
    m_totpLabel->setVisible(true);
    m_totp->setFocus();
    m_message->setText(QStringLiteral("Enter the code from your authenticator."));
    return;
  case SignInResult::LockedOut:
    updateLockState();
    return;
  case SignInResult::WrongTotp:
    m_message->setText(QStringLiteral("Wrong authenticator code."));
    m_totp->clear();
    break;
  case SignInResult::WrongPassword:
    m_message->setText(m_auth.lastError().isEmpty() ? QStringLiteral("Wrong password.")
                                                    : m_auth.lastError());
    m_password->selectAll();
    break;
  case SignInResult::NotSetUp:
  case SignInResult::Error:
    m_message->setText(m_auth.lastError().isEmpty() ? QStringLiteral("Sign-in is not available.")
                                                    : m_auth.lastError());
    break;
  }
  if (now < m_auth.lockedUntil())
    updateLockState();
}

} // namespace zledger
