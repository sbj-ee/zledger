#pragma once

#include <QDate>

#include "Database.hpp"
#include "Model.hpp"

#include <QDialog>
#include <functional>

class QCheckBox;
class QComboBox;
class QDateEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTimer;

namespace zledger {

// Account name, type and starting balance. Used for New Account and Edit Account.
class AccountDialog : public QDialog {
  Q_OBJECT
public:
  explicit AccountDialog(QWidget *parent = nullptr);
  void setAccount(const Account &account);
  // When the account has entries, the type cannot be changed.
  void setTypeLocked(int entries);

  Account account() const { return m_account; }

private:
  void updateBalanceLabel();
  void tryAccept();
  void showError(const QString &message);

  Account m_account;
  QLineEdit *m_name = nullptr;
  QComboBox *m_type = nullptr;
  QLineEdit *m_balance = nullptr;
  QLabel *m_balanceLabel = nullptr;
  QDateEdit *m_openingDate = nullptr;
  QLabel *m_error = nullptr;
  QLabel *m_typeNote = nullptr;
};

// Bank entry editor. In add mode, Enter saves and starts the next entry.
class BankEntryDialog : public QDialog {
  Q_OBJECT
public:
  using SaveFn = std::function<bool(BankEntry &entry, QString *error)>;

  BankEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent = nullptr,
                  bool creditCard = false);
  void setOpeningDate(QDate date) { m_openingDate = date; }
  void setEntry(const BankEntry &entry);
  BankEntry entry() const { return m_entry; }
  int savedCount() const { return m_savedCount; }

protected:
  void keyPressEvent(QKeyEvent *event) override;

private:
  void saveCurrent();
  void resetForNext();
  void showError(const QString &message);
  bool collect(BankEntry *entry, QString *error);

  qint64 m_accountId = 0;
  QDate m_openingDate;
  bool m_adding = true;
  bool m_creditCard = false;
  SaveFn m_save;
  BankEntry m_entry;
  int m_savedCount = 0;
  QDateEdit *m_date = nullptr;
  QLineEdit *m_type = nullptr;
  QComboBox *m_kind = nullptr; // credit card entry kind
  QLineEdit *m_number = nullptr;
  QLineEdit *m_description = nullptr;
  QLineEdit *m_amount = nullptr;
  QLineEdit *m_category = nullptr;
  QCheckBox *m_cleared = nullptr;
  QCheckBox *m_reconciled = nullptr;
  QLineEdit *m_notes = nullptr;
  QLineEdit *m_transfer = nullptr;
  QLabel *m_error = nullptr;
};

// Brokerage entry editor. savedSymbol is the symbol stored by the last save.
class BrokerageEntryDialog : public QDialog {
  Q_OBJECT
public:
  using SaveFn = std::function<bool(BrokerageEntry &entry, QString *error)>;

  BrokerageEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent = nullptr);
  void setOpeningDate(QDate date) { m_openingDate = date; }
  void setEntry(const BrokerageEntry &entry);
  BrokerageEntry entry() const { return m_entry; }
  int savedCount() const { return m_savedCount; }
  QStringList savedSymbols() const { return m_savedSymbols; }

protected:
  void keyPressEvent(QKeyEvent *event) override;

signals:
  // Emitted after the user leaves the symbol field, debounced.
  void symbolEntered(const QString &symbol);

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  void scheduleSymbolFetch();
  void updateFieldHints();
  void saveCurrent();
  void resetForNext();
  void showError(const QString &message);
  bool collect(BrokerageEntry *entry, QString *error);

  qint64 m_accountId = 0;
  QDate m_openingDate;
  bool m_adding = true;
  SaveFn m_save;
  BrokerageEntry m_entry;
  int m_savedCount = 0;
  QStringList m_savedSymbols;
  QDateEdit *m_date = nullptr;
  QComboBox *m_type = nullptr;
  QLineEdit *m_description = nullptr;
  QLineEdit *m_symbol = nullptr;
  QLineEdit *m_name = nullptr; // holding name; required when the symbol is blank
  QTimer *m_symbolTimer = nullptr;
  QLineEdit *m_shares = nullptr;
  QLineEdit *m_price = nullptr;
  QLineEdit *m_cost = nullptr;
  QLabel *m_costLabel = nullptr;
  QLineEdit *m_fees = nullptr;
  QLineEdit *m_cash = nullptr;
  QLineEdit *m_notes = nullptr;
  QLabel *m_error = nullptr;
};

// Holding editor (0.7.0): name, optional ticker, manual price and its date.
class HoldingDialog : public QDialog {
  Q_OBJECT
public:
  explicit HoldingDialog(Security security, QWidget *parent = nullptr);
  Security security() const { return m_security; }
  // Validates the fields into the security. Returns an error message or empty.
  QString collect(Security *out) const;

private:
  void updateManualState();
  Security m_security;
  QLineEdit *m_name = nullptr;
  QLineEdit *m_ticker = nullptr;
  QCheckBox *m_manual = nullptr;
  QLineEdit *m_price = nullptr;
  QDateEdit *m_asOf = nullptr;
  QLabel *m_error = nullptr;
};

// Lists the open holdings of one brokerage account; Edit opens HoldingDialog.
class HoldingsDialog : public QDialog {
  Q_OBJECT
public:
  HoldingsDialog(Database &db, qint64 accountId, QWidget *parent = nullptr);
  bool changed() const { return m_changed; }
  void editSelected();

private:
  void reload();
  Database &m_db;
  qint64 m_accountId = 0;
  bool m_changed = false;
  QTableWidget *m_table = nullptr;
  QPushButton *m_edit = nullptr;
};

} // namespace zledger
