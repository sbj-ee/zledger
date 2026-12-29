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
  void tryAccept();
  void showError(const QString &message);

  Account m_account;
  QLineEdit *m_name = nullptr;
  QComboBox *m_type = nullptr;
  QLineEdit *m_balance = nullptr;
  QDateEdit *m_openingDate = nullptr;
  QLabel *m_error = nullptr;
  QLabel *m_typeNote = nullptr;
};

// Bank entry editor. In add mode, Enter saves and starts the next entry.
class BankEntryDialog : public QDialog {
  Q_OBJECT
public:
  using SaveFn = std::function<bool(BankEntry &entry, QString *error)>;

  BankEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent = nullptr);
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
  SaveFn m_save;
  BankEntry m_entry;
  int m_savedCount = 0;
  QDateEdit *m_date = nullptr;
  QLineEdit *m_type = nullptr;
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

} // namespace zledger
