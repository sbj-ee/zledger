#include "Editors.hpp"

#include "EntryRules.hpp"
#include "Theme.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace zledger {
namespace {

QLabel *errorLabel(QWidget *parent) {
  auto *label = new QLabel(parent);
  label->setObjectName(QStringLiteral("editorError"));
  label->setWordWrap(true);
  label->setStyleSheet(QStringLiteral("color: #a62922;"));
  label->hide();
  return label;
}

void setErrorText(QLabel *label, const QString &message) {
  label->setText(message);
  label->setVisible(!message.isEmpty());
}

QString centsText(Cents cents) {
  QString s = formatCents(cents);
  s.remove(QLatin1Char('$'));
  return s;
}

QString openingWarningText(QDate date, QDate opening) {
  return QStringLiteral("Warning: saved an entry dated %1, before the opening balance date (%2). "
                        "It is shown in the register but is not added to the balance.")
      .arg(date.toString(Qt::ISODate), opening.toString(Qt::ISODate));
}

void updateOpeningWarning(QDialog *dialog, QDate date, QDate opening) {
  auto *warning = dialog->findChild<QLabel *>(QStringLiteral("openingDateWarning"));
  if (!warning)
    return;
  const bool before = opening.isValid() && date.isValid() && date < opening;
  warning->setText(before ? openingWarningText(date, opening) : QString());
  warning->setVisible(before);
}

QDialogButtonBox *buttons(QDialog *dialog, const QString &saveText, bool enterActivatesSave) {
  auto *box = new QDialogButtonBox(dialog);
  auto *save = box->addButton(saveText, QDialogButtonBox::AcceptRole);
  save->setObjectName(QStringLiteral("saveButton"));
  save->setDefault(enterActivatesSave);
  save->setAutoDefault(enterActivatesSave);
  auto *cancel = box->addButton(QDialogButtonBox::Cancel);
  cancel->setAutoDefault(false);
  cancel->setDefault(false);
  return box;
}

} // namespace

AccountDialog::AccountDialog(QWidget *parent) : QDialog(parent) {
  theme::apply(this);
  setObjectName(QStringLiteral("accountDialog"));
  setWindowTitle(QStringLiteral("New Account"));
  setModal(true);
  setMinimumWidth(420);

  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  m_name = new QLineEdit(this);
  m_name->setObjectName(QStringLiteral("accountName"));
  m_type = new QComboBox(this);
  m_type->setObjectName(QStringLiteral("accountType"));
  m_type->addItem(QStringLiteral("Bank"), static_cast<int>(AccountType::Bank));
  m_type->addItem(QStringLiteral("Brokerage"), static_cast<int>(AccountType::Brokerage));
  m_balance = new QLineEdit(this);
  m_balance->setObjectName(QStringLiteral("startingBalance"));
  m_balance->setPlaceholderText(QStringLiteral("0.00"));
  form->addRow(QStringLiteral("Name:"), m_name);
  form->addRow(QStringLiteral("Type:"), m_type);
  m_typeNote = new QLabel(this);
  m_typeNote->setObjectName(QStringLiteral("accountTypeNote"));
  m_typeNote->setWordWrap(true);
  m_typeNote->setContentsMargins(0, theme::scaled(2), 0, theme::scaled(3));
  m_typeNote->hide();
  form->addRow(QString(), m_typeNote);
  form->addRow(QStringLiteral("Starting balance:"), m_balance);
  m_openingDate = new QDateEdit(QDate::currentDate(), this);
  m_openingDate->setObjectName(QStringLiteral("openingDate"));
  m_openingDate->setCalendarPopup(true);
  m_openingDate->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
  m_openingDate->setToolTip(QStringLiteral("Date of the starting balance. Earlier entries are shown but not added to the balance."));
  form->addRow(QStringLiteral("Opening balance date:"), m_openingDate);
  layout->addLayout(form);
  m_error = errorLabel(this);
  layout->addWidget(m_error);

  auto *box = buttons(this, QStringLiteral("Save"), true);
  layout->addWidget(box);
  connect(box, &QDialogButtonBox::accepted, this, &AccountDialog::tryAccept);
  connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
  m_name->setFocus();
}

void AccountDialog::setAccount(const Account &account) {
  m_account = account;
  setWindowTitle(QStringLiteral("Edit Account"));
  setMinimumWidth(560);
  m_name->setText(account.name);
  m_type->setCurrentIndex(account.type == AccountType::Brokerage ? 1 : 0);
  m_balance->setText(centsText(account.startingBalance));
  m_openingDate->setDate(account.openingDate.isValid() ? account.openingDate : QDate::currentDate());
  m_openingDate->setEnabled(true);
  m_openingDate->setReadOnly(false);
  m_name->setEnabled(true);
  m_name->setReadOnly(false);
  m_balance->setEnabled(true);
  m_balance->setReadOnly(false);
}

void AccountDialog::setTypeLocked(int entries) {
  const bool locked = entries > 0;
  m_type->setEnabled(!locked);
  QString note;
  if (locked) {
    note = entries == 1 ? QStringLiteral("Type can't change while this account has 1 entry.")
                        : QStringLiteral("Type can't change while this account has %1 entries.").arg(entries);
  }
  m_type->setToolTip(note);
  m_typeNote->setText(note);
  m_typeNote->setVisible(locked);
}

void AccountDialog::showError(const QString &message) { setErrorText(m_error, message); }

void AccountDialog::tryAccept() {
  Cents balance = 0;
  const QString error = validateAccount(m_name->text(), m_balance->text(), &balance);
  if (!error.isEmpty()) {
    showError(error);
    return;
  }
  m_account.name = m_name->text().trimmed();
  m_account.type = m_type->currentIndex() == 1 ? AccountType::Brokerage : AccountType::Bank;
  m_account.startingBalance = balance;
  m_account.openingDate = m_openingDate->date();
  accept();
}

BankEntryDialog::BankEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent)
    : QDialog(parent), m_accountId(accountId), m_adding(adding), m_save(std::move(save)) {
  theme::apply(this);
  setObjectName(QStringLiteral("bankEntryDialog"));
  setWindowTitle(adding ? QStringLiteral("New Entry") : QStringLiteral("Edit Entry"));
  setModal(true);
  setMinimumWidth(460);

  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  m_date = new QDateEdit(QDate::currentDate(), this);
  m_date->setObjectName(QStringLiteral("entryDate"));
  m_date->setCalendarPopup(true);
  m_date->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
  m_type = new QLineEdit(this);
  m_type->setObjectName(QStringLiteral("entryType"));
  m_number = new QLineEdit(this);
  m_number->setObjectName(QStringLiteral("entryNumber"));
  m_description = new QLineEdit(this);
  m_description->setObjectName(QStringLiteral("entryDescription"));
  m_amount = new QLineEdit(this);
  m_amount->setObjectName(QStringLiteral("entryAmount"));
  m_category = new QLineEdit(this);
  m_category->setObjectName(QStringLiteral("entryCategory"));
  m_cleared = new QCheckBox(QStringLiteral("Cleared"), this);
  m_cleared->setObjectName(QStringLiteral("entryCleared"));
  m_reconciled = new QCheckBox(QStringLiteral("Reconciled"), this);
  m_reconciled->setObjectName(QStringLiteral("entryReconciled"));
  // Reconciled is set only by finishing a reconcile (Account > Reconcile...).
  m_reconciled->setEnabled(false);
  m_reconciled->setToolTip(QStringLiteral("Set only by finishing a reconcile (Account > Reconcile…)."));
  m_notes = new QLineEdit(this);
  m_notes->setObjectName(QStringLiteral("entryNotes"));
  m_transfer = new QLineEdit(this);
  m_transfer->setObjectName(QStringLiteral("entryTransfer"));
  m_transfer->setPlaceholderText(QStringLiteral("Optional transfer number"));

  form->addRow(QStringLiteral("Date:"), m_date);
  form->addRow(QStringLiteral("Type:"), m_type);
  form->addRow(QStringLiteral("Number:"), m_number);
  form->addRow(QStringLiteral("Description:"), m_description);
  form->addRow(QStringLiteral("Amount:"), m_amount);
  form->addRow(QStringLiteral("Category:"), m_category);
  form->addRow(QString(), m_cleared);
  form->addRow(QString(), m_reconciled);
  form->addRow(QStringLiteral("Notes:"), m_notes);
  form->addRow(QStringLiteral("Transfer link:"), m_transfer);
  layout->addLayout(form);

  if (adding) {
    auto *hint = new QLabel(QStringLiteral("Enter saves and starts the next entry. Esc cancels."), this);
    hint->setObjectName(QStringLiteral("entryHint"));
    layout->addWidget(hint);
  }
  auto *openingWarning = new QLabel(this);
  openingWarning->setObjectName(QStringLiteral("openingDateWarning"));
  openingWarning->setWordWrap(true);
  openingWarning->hide();
  layout->addWidget(openingWarning);
  m_error = errorLabel(this);
  layout->addWidget(m_error);
  auto *box = buttons(this, QStringLiteral("Save"), false);
  layout->addWidget(box);
  connect(box, &QDialogButtonBox::accepted, this, &BankEntryDialog::saveCurrent);
  connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
  m_date->setFocus();
}

void BankEntryDialog::setEntry(const BankEntry &entry) {
  m_entry = entry;
  m_date->setDate(entry.date);
  m_type->setText(entry.type);
  m_number->setText(entry.number);
  m_description->setText(entry.description);
  m_amount->setText(centsText(entry.amount));
  m_category->setText(entry.category);
  m_cleared->setChecked(entry.cleared);
  m_reconciled->setChecked(entry.reconciled);
  m_notes->setText(entry.notes);
  m_transfer->setText(entry.transferId ? QString::number(*entry.transferId) : QString());
}

void BankEntryDialog::showError(const QString &message) { setErrorText(m_error, message); }

bool BankEntryDialog::collect(BankEntry *entry, QString *error) {
  *entry = m_entry;
  entry->accountId = m_accountId;
  entry->date = m_date->date();
  QString message = validateDate(entry->date);
  if (!message.isEmpty()) {
    *error = message;
    return false;
  }
  message = validateBankAmount(m_amount->text(), &entry->amount);
  if (!message.isEmpty()) {
    *error = message;
    m_amount->setFocus();
    return false;
  }
  message = validateTransferLink(m_transfer->text(), &entry->transferId);
  if (!message.isEmpty()) {
    *error = message;
    m_transfer->setFocus();
    return false;
  }
  entry->type = m_type->text().trimmed();
  entry->number = m_number->text().trimmed();
  entry->description = m_description->text().trimmed();
  entry->category = m_category->text().trimmed();
  entry->notes = m_notes->text().trimmed();
  entry->cleared = m_cleared->isChecked();
  entry->reconciled = m_reconciled->isChecked();
  return true;
}

void BankEntryDialog::saveCurrent() {
  BankEntry entry;
  QString error;
  if (!collect(&entry, &error)) {
    showError(error);
    return;
  }
  if (m_save && !m_save(entry, &error)) {
    showError(error.isEmpty() ? QStringLiteral("Could not save the entry.") : error);
    return;
  }
  m_entry = entry;
  ++m_savedCount;
  updateOpeningWarning(this, entry.date, m_openingDate);
  showError({});
  if (m_adding)
    resetForNext();
  else
    accept();
}

void BankEntryDialog::resetForNext() {
  m_entry = BankEntry{};
  m_entry.accountId = m_accountId;
  m_date->setDate(QDate::currentDate());
  m_type->clear();
  m_number->clear();
  m_description->clear();
  m_amount->clear();
  m_category->clear();
  m_cleared->setChecked(false);
  m_reconciled->setChecked(false);
  m_notes->clear();
  m_transfer->clear();
  m_date->setFocus();
}

void BankEntryDialog::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    saveCurrent();
    return;
  }
  QDialog::keyPressEvent(event);
}

BrokerageEntryDialog::BrokerageEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent)
    : QDialog(parent), m_accountId(accountId), m_adding(adding), m_save(std::move(save)) {
  theme::apply(this);
  setObjectName(QStringLiteral("brokerageEntryDialog"));
  setWindowTitle(adding ? QStringLiteral("New Entry") : QStringLiteral("Edit Entry"));
  setModal(true);
  setMinimumWidth(460);

  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  m_date = new QDateEdit(QDate::currentDate(), this);
  m_date->setObjectName(QStringLiteral("entryDate"));
  m_date->setCalendarPopup(true);
  m_date->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
  m_type = new QComboBox(this);
  m_type->setObjectName(QStringLiteral("entryType"));
  m_type->addItems(brokerageTypes());
  m_description = new QLineEdit(this);
  m_description->setObjectName(QStringLiteral("entryDescription"));
  m_symbol = new QLineEdit(this);
  m_symbol->setObjectName(QStringLiteral("entrySymbol"));
  m_symbolTimer = new QTimer(this);
  m_symbolTimer->setSingleShot(true);
  m_symbolTimer->setInterval(350);
  connect(m_symbolTimer, &QTimer::timeout, this, [this] {
    const QString symbol = normalizeSymbol(m_symbol->text());
    if (!symbol.isEmpty())
      emit symbolEntered(symbol);
  });
  m_symbol->installEventFilter(this);
  connect(m_symbol, &QLineEdit::editingFinished, this, &BrokerageEntryDialog::scheduleSymbolFetch);
  // Debounce changes made while a fetch is pending, and use the latest text.
  connect(m_symbol, &QLineEdit::textChanged, this, [this] {
    if (m_symbolTimer->isActive())
      m_symbolTimer->start();
  });
  m_shares = new QLineEdit(this);
  m_shares->setObjectName(QStringLiteral("entryShares"));
  m_price = new QLineEdit(this);
  m_price->setObjectName(QStringLiteral("entryPrice"));
  m_cost = new QLineEdit(this);
  m_cost->setObjectName(QStringLiteral("entryCost"));
  m_costLabel = new QLabel(QStringLiteral("Cost basis (pre-fee):"), this);
  m_costLabel->setObjectName(QStringLiteral("entryCostLabel"));
  m_fees = new QLineEdit(this);
  m_fees->setObjectName(QStringLiteral("entryFees"));
  m_fees->setToolTip(QStringLiteral("Added to cost basis on buys, reinvests, and transfers in; deducted from cash on buys, sells, and fees."));
  m_cash = new QLineEdit(this);
  m_cash->setObjectName(QStringLiteral("entryCash"));
  m_cash->setPlaceholderText(QStringLiteral("Optional override"));
  m_cash->setToolTip(QStringLiteral("Optional signed override for this entry's cash effect. Leave blank to compute from the fields above."));
  m_notes = new QLineEdit(this);
  m_notes->setObjectName(QStringLiteral("entryNotes"));

  form->addRow(QStringLiteral("Date:"), m_date);
  form->addRow(QStringLiteral("Type:"), m_type);
  form->addRow(QStringLiteral("Description:"), m_description);
  form->addRow(QStringLiteral("Symbol:"), m_symbol);
  form->addRow(QStringLiteral("Shares:"), m_shares);
  form->addRow(QStringLiteral("Price:"), m_price);
  form->addRow(m_costLabel, m_cost);
  form->addRow(QStringLiteral("Fees:"), m_fees);
  form->addRow(QStringLiteral("Cash amount:"), m_cash);
  form->addRow(QStringLiteral("Notes:"), m_notes);
  connect(m_type, &QComboBox::currentTextChanged, this, &BrokerageEntryDialog::updateFieldHints);
  updateFieldHints();
  layout->addLayout(form);
  if (adding) {
    auto *hint = new QLabel(QStringLiteral("Enter saves and starts the next entry. Esc cancels."), this);
    hint->setObjectName(QStringLiteral("entryHint"));
    layout->addWidget(hint);
  }
  auto *openingWarning = new QLabel(this);
  openingWarning->setObjectName(QStringLiteral("openingDateWarning"));
  openingWarning->setWordWrap(true);
  openingWarning->hide();
  layout->addWidget(openingWarning);
  m_error = errorLabel(this);
  layout->addWidget(m_error);
  auto *box = buttons(this, QStringLiteral("Save"), false);
  layout->addWidget(box);
  connect(box, &QDialogButtonBox::accepted, this, &BrokerageEntryDialog::saveCurrent);
  connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
  m_date->setFocus();
}

void BrokerageEntryDialog::updateFieldHints() {
  const QString type = m_type->currentText();
  QString label = QStringLiteral("Cost basis:");
  QString tip;
  if (type == QLatin1String("buy")) {
    label = QStringLiteral("Cost basis (pre-fee):");
    tip = QStringLiteral("Total purchase amount before fees. Fees are added to cost basis and cash outflow.");
  } else if (type == QLatin1String("sell")) {
    label = QStringLiteral("Proceeds (pre-fee):");
    tip = QStringLiteral("Gross sale proceeds before fees. Fees are deducted from cash received.");
  } else if (type == QLatin1String("div") || type == QLatin1String("interest")) {
    label = QStringLiteral("Amount:");
    tip = QStringLiteral("Amount added to cash unless Cash amount overrides it.");
  } else if (type == QLatin1String("fee")) {
    label = QStringLiteral("Amount (pre-fee):");
    tip = QStringLiteral("Added with Fees and deducted from cash unless Cash amount overrides it.");
  } else if (type == QLatin1String("reinvest") || type == QLatin1String("transfer_in")) {
    label = QStringLiteral("Cost basis (pre-fee):");
    tip = QStringLiteral("Cost basis before fees; fees are added to position cost basis. No cash effect unless Cash amount is set.");
  } else {
    tip = QStringLiteral("No default effect on cash balance unless Cash amount is set.");
  }
  m_costLabel->setText(label);
  m_costLabel->setToolTip(tip);
  m_cost->setToolTip(tip);
}

void BrokerageEntryDialog::scheduleSymbolFetch() {
  if (!m_symbol->text().trimmed().isEmpty())
    m_symbolTimer->start();
}

bool BrokerageEntryDialog::eventFilter(QObject *watched, QEvent *event) {
  if (watched == m_symbol && event->type() == QEvent::FocusOut)
    scheduleSymbolFetch();
  return QDialog::eventFilter(watched, event);
}

void BrokerageEntryDialog::setEntry(const BrokerageEntry &entry) {
  m_entry = entry;
  m_date->setDate(entry.date);
  const int index = m_type->findText(entry.type);
  if (index >= 0)
    m_type->setCurrentIndex(index);
  m_description->setText(entry.description);
  m_symbol->setText(entry.symbol);
  m_shares->setText(entry.shares == 0 ? QString() : formatSharesE6(entry.shares));
  m_price->setText(entry.pricePerShare ? formatPriceE4(*entry.pricePerShare) : QString());
  m_cost->setText(centsText(entry.costBasis));
  m_fees->setText(entry.fees == 0 ? QString() : centsText(entry.fees));
  m_cash->setText(entry.cashAmount ? centsText(*entry.cashAmount) : QString());
  m_notes->setText(entry.notes);
  updateFieldHints();
}

void BrokerageEntryDialog::showError(const QString &message) { setErrorText(m_error, message); }

bool BrokerageEntryDialog::collect(BrokerageEntry *entry, QString *error) {
  *entry = m_entry;
  entry->accountId = m_accountId;
  entry->date = m_date->date();
  QString message = validateDate(entry->date);
  if (!message.isEmpty()) {
    *error = message;
    return false;
  }
  entry->type = m_type->currentText();
  if (!isBrokerageType(entry->type)) {
    *error = QStringLiteral("Choose a brokerage transaction type.");
    return false;
  }
  entry->symbol = normalizeSymbol(m_symbol->text());
  const bool needsShares = entry->type == QLatin1String("buy") || entry->type == QLatin1String("sell") ||
                           entry->type == QLatin1String("reinvest") || entry->type == QLatin1String("split") ||
                           entry->type == QLatin1String("transfer_in") || entry->type == QLatin1String("transfer_out");
  if (needsShares && entry->symbol.isEmpty()) {
    *error = QStringLiteral("Enter a symbol.");
    m_symbol->setFocus();
    return false;
  }
  message = validateShares(m_shares->text(), &entry->shares, needsShares);
  if (!message.isEmpty()) {
    *error = message;
    m_shares->setFocus();
    return false;
  }
  message = validatePrice(m_price->text(), &entry->pricePerShare);
  if (!message.isEmpty()) {
    *error = message;
    m_price->setFocus();
    return false;
  }
  if (m_cost->text().trimmed().isEmpty()) {
    entry->costBasis = 0;
  } else {
    const auto cost = parseCents(m_cost->text());
    if (!cost) {
      *error = QStringLiteral("Enter the cost basis in dollars and cents, or leave it blank.");
      m_cost->setFocus();
      return false;
    }
    entry->costBasis = *cost;
  }
  message = validateFees(m_fees->text(), &entry->fees);
  if (!message.isEmpty()) {
    *error = message;
    m_fees->setFocus();
    return false;
  }
  message = validateOptionalCents(m_cash->text(), &entry->cashAmount, QStringLiteral("the cash amount"));
  if (!message.isEmpty()) {
    *error = message;
    m_cash->setFocus();
    return false;
  }
  entry->description = m_description->text().trimmed();
  entry->notes = m_notes->text().trimmed();
  return true;
}

void BrokerageEntryDialog::saveCurrent() {
  BrokerageEntry entry;
  QString error;
  if (!collect(&entry, &error)) {
    showError(error);
    return;
  }
  if (m_save && !m_save(entry, &error)) {
    showError(error.isEmpty() ? QStringLiteral("Could not save the entry.") : error);
    return;
  }
  // The save path fetches the quote itself.
  m_symbolTimer->stop();
  m_entry = entry;
  ++m_savedCount;
  updateOpeningWarning(this, entry.date, m_openingDate);
  if (!entry.symbol.isEmpty() && !m_savedSymbols.contains(entry.symbol))
    m_savedSymbols << entry.symbol;
  showError({});
  if (m_adding)
    resetForNext();
  else
    accept();
}

void BrokerageEntryDialog::resetForNext() {
  m_entry = BrokerageEntry{};
  m_entry.accountId = m_accountId;
  m_date->setDate(QDate::currentDate());
  m_type->setCurrentIndex(0);
  m_description->clear();
  m_symbol->clear();
  m_shares->clear();
  m_price->clear();
  m_cost->clear();
  m_fees->clear();
  m_cash->clear();
  m_notes->clear();
  updateFieldHints();
  m_date->setFocus();
}

void BrokerageEntryDialog::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    saveCurrent();
    return;
  }
  QDialog::keyPressEvent(event);
}

} // namespace zledger
