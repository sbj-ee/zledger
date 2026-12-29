#pragma once

#include "Auth.hpp"

#include <QDialog>

class QLabel;
class QLineEdit;
class QPushButton;

namespace zledger {

// First-run setup: creates the single user. There are no default credentials
// and no way to add more users.
class SetupDialog : public QDialog {
  Q_OBJECT
public:
  explicit SetupDialog(AuthManager &auth, QWidget *parent = nullptr);

private:
  void submit();
  AuthManager &m_auth;
  QLineEdit *m_password;
  QLineEdit *m_confirm;
  QLabel *m_message;
};

// Sign-in / unlock dialog shown before any ledger window or data is shown,
// and again after Lock or the idle timeout.
class LoginDialog : public QDialog {
  Q_OBJECT
public:
  explicit LoginDialog(AuthManager &auth, QWidget *parent = nullptr);

private:
  void submit();
  void updateLockState();

  AuthManager &m_auth;
  QLineEdit *m_password;
  QLineEdit *m_totp;
  QLabel *m_totpLabel;
  QLabel *m_message;
  QPushButton *m_unlock;
  QTimer *m_lockTimer;
};

} // namespace zledger
