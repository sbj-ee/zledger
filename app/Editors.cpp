#include "Editors.hpp"

#include "EntryRules.hpp"
#include "Theme.hpp"
#include "Valuation.hpp"

#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QSet>

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QTimer>
#include <QLabel>
#include <QLineEdit>
#include <QHeaderView>
#include <QTableWidget>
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
  m_type->addItem(QStringLiteral("Credit Card"), static_cast<int>(AccountType::CreditCard));
  m_balance = new QLineEdit(this);
  theme::applyMoneyFont(m_balance);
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
  m_balanceLabel = new QLabel(QStringLiteral("Starting balance:"), this);
  form->addRow(m_balanceLabel, m_balance);
  connect(m_type, &QComboBox::currentIndexChanged, this, [this] { updateBalanceLabel(); });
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
  m_type->setCurrentIndex(qMax(0, m_type->findData(static_cast<int>(account.type))));
  updateBalanceLabel();
  m_balance->setText(centsText(account.startingBalance));
  m_openingDate->setDate(account.openingDate.isValid() ? account.openingDate : QDate::currentDate());
  m_openingDate->setEnabled(true);
  m_openingDate->setReadOnly(false);
  m_name->setEnabled(true);
  m_name->setReadOnly(false);
  m_balance->setEnabled(true);
  m_balance->setReadOnly(false);
}

void AccountDialog::updateBalanceLabel() {
  const bool card = static_cast<AccountType>(m_type->currentData().toInt()) == AccountType::CreditCard;
  m_balanceLabel->setText(card ? QStringLiteral("Amount owed:") : QStringLiteral("Starting balance:"));
  m_balance->setToolTip(card ? QStringLiteral("Amount owed on the opening balance date, from the statement. "
                                             "Enter it as a positive amount.")
                             : QString());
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
  m_account.type = static_cast<AccountType>(m_type->currentData().toInt());
  m_account.startingBalance = balance;
  m_account.openingDate = m_openingDate->date();
  accept();
}

BankEntryDialog::BankEntryDialog(qint64 accountId, bool adding, SaveFn save, QWidget *parent, bool creditCard)
    : QDialog(parent), m_accountId(accountId), m_adding(adding), m_creditCard(creditCard), m_save(std::move(save)) {
  theme::apply(this);
  setObjectName(creditCard ? QStringLiteral("creditCardEntryDialog") : QStringLiteral("bankEntryDialog"));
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
  if (m_creditCard) {
    m_kind = new QComboBox(this);
    m_kind->setObjectName(QStringLiteral("entryKind"));
    for (const QString &kind : creditCardKinds())
      m_kind->addItem(creditCardKindLabel(kind), kind);
    m_kind->setToolTip(QStringLiteral("Charge, and Fee/Interest, increase the amount owed. "
                                      "Payment, and Refund, decrease it."));
  }
  m_number = new QLineEdit(this);
  m_number->setObjectName(QStringLiteral("entryNumber"));
  m_description = new QLineEdit(this);
  m_description->setObjectName(QStringLiteral("entryDescription"));
  m_amount = new QLineEdit(this);
  m_amount->setObjectName(QStringLiteral("entryAmount"));
  theme::applyMoneyFont(m_amount);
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
  if (m_creditCard) {
    m_type->hide();
    form->addRow(QStringLiteral("Type:"), m_kind);
  } else {
    form->addRow(QStringLiteral("Type:"), m_type);
  }
  form->addRow(QStringLiteral("Number:"), m_number);
  form->addRow(m_creditCard ? QStringLiteral("Payee/Description:") : QStringLiteral("Description:"), m_description);
  form->addRow(QStringLiteral("Amount:"), m_amount);
  if (m_creditCard) {
    m_amount->setPlaceholderText(QStringLiteral("0.00"));
    m_amount->setToolTip(QStringLiteral("Enter the amount as a positive number. The type decides whether it "
                                        "increases or decreases the amount owed."));
  }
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
  if (m_creditCard) {
    const int index = m_kind->findData(entry.type);
    m_kind->setCurrentIndex(index >= 0 ? index : 0);
  }
  m_number->setText(entry.number);
  m_description->setText(entry.description);
  m_amount->setText(centsText(m_creditCard ? (entry.amount < 0 ? -entry.amount : entry.amount) : entry.amount));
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
  if (message.isEmpty() && m_creditCard) {
    if (entry->amount < 0)
      message = QStringLiteral("Enter the amount as a positive number. The type decides whether it increases "
                               "or decreases the amount owed.");
    else if (entry->amount == 0)
      message = QStringLiteral("Enter an amount greater than $0.00.");
  }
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
  if (m_creditCard) {
    entry->type = m_kind->currentData().toString();
    if (!creditCardKindIncreasesOwed(entry->type))
      entry->amount = -entry->amount;
  } else {
    entry->type = m_type->text().trimmed();
  }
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
  if (m_creditCard)
    m_kind->setCurrentIndex(0);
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
  m_symbol->setToolTip(QStringLiteral("Optional. Leave blank for a fund or bond without a ticker, and enter its name."));
  m_name = new QLineEdit(this);
  m_name->setObjectName(QStringLiteral("entryHoldingName"));
  m_name->setToolTip(QStringLiteral("Name of the holding. Required when there is no symbol. A holding without a symbol is priced by hand."));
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
  theme::applyMoneyFont(m_shares);
  m_shares->setObjectName(QStringLiteral("entryShares"));
  m_price = new QLineEdit(this);
  theme::applyMoneyFont(m_price);
  m_price->setObjectName(QStringLiteral("entryPrice"));
  m_cost = new QLineEdit(this);
  theme::applyMoneyFont(m_cost);
  m_cost->setObjectName(QStringLiteral("entryCost"));
  m_costLabel = new QLabel(QStringLiteral("Cost basis (pre-fee):"), this);
  m_costLabel->setObjectName(QStringLiteral("entryCostLabel"));
  m_fees = new QLineEdit(this);
  theme::applyMoneyFont(m_fees);
  m_fees->setObjectName(QStringLiteral("entryFees"));
  m_fees->setToolTip(QStringLiteral("Added to cost basis on buys, reinvests, and transfers in; deducted from cash on buys, sells, and fees."));
  m_cash = new QLineEdit(this);
  theme::applyMoneyFont(m_cash);
  m_cash->setObjectName(QStringLiteral("entryCash"));
  m_cash->setPlaceholderText(QStringLiteral("Optional override"));
  m_cash->setToolTip(QStringLiteral("Optional signed override for this entry's cash effect. Leave blank to compute from the fields above."));
  m_notes = new QLineEdit(this);
  m_notes->setObjectName(QStringLiteral("entryNotes"));

  form->addRow(QStringLiteral("Date:"), m_date);
  form->addRow(QStringLiteral("Type:"), m_type);
  form->addRow(QStringLiteral("Description:"), m_description);
  form->addRow(QStringLiteral("Symbol:"), m_symbol);
  form->addRow(QStringLiteral("Holding name:"), m_name);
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
  m_name->setText(entry.holdingName == entry.symbol ? QString() : entry.holdingName);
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
  entry->holdingName = m_name->text().trimmed();
  if (needsShares && entry->symbol.isEmpty() && entry->holdingName.isEmpty()) {
    *error = QStringLiteral("Enter a symbol, or a holding name if there is no ticker.");
    m_symbol->setFocus();
    return false;
  }
  // Keep the existing holding when neither the symbol nor the name changed,
  // so editing an entry never moves it to another holding.
  const bool sameSymbol = entry->symbol == m_entry.symbol;
  const bool sameName = entry->holdingName.isEmpty() || entry->holdingName == m_entry.holdingName ||
                        (m_entry.holdingName == m_entry.symbol && entry->holdingName.isEmpty());
  entry->securityId = (m_entry.securityId > 0 && sameSymbol && sameName) ? m_entry.securityId : 0;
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
  m_name->clear();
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


HoldingDialog::HoldingDialog(Security security, QWidget *parent) : QDialog(parent), m_security(std::move(security)) {
  theme::apply(this);
  setObjectName(QStringLiteral("holdingDialog"));
  setWindowTitle(QStringLiteral("Edit Holding"));
  setModal(true);
  setMinimumWidth(440);
  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  m_name = new QLineEdit(m_security.name, this);
  m_name->setObjectName(QStringLiteral("holdingName"));
  m_ticker = new QLineEdit(m_security.ticker, this);
  m_ticker->setObjectName(QStringLiteral("holdingTicker"));
  m_ticker->setToolTip(QStringLiteral("Optional. A holding without a ticker is priced by hand."));
  m_manual = new QCheckBox(QStringLiteral("Manual price (skip quote updates)"), this);
  m_manual->setObjectName(QStringLiteral("holdingManual"));
  m_manual->setChecked(m_security.isManual());
  m_price = new QLineEdit(this);
  theme::applyMoneyFont(m_price);
  m_price->setObjectName(QStringLiteral("holdingManualPrice"));
  if (m_security.manualPriceValue)
    m_price->setText(formatPriceE4(*m_security.manualPriceValue));
  m_price->setToolTip(QStringLiteral("Price per share, entered by hand."));
  m_asOf = new QDateEdit(m_security.manualPriceAsOf.isValid() ? m_security.manualPriceAsOf : QDate::currentDate(), this);
  m_asOf->setObjectName(QStringLiteral("holdingManualAsOf"));
  m_asOf->setCalendarPopup(true);
  m_asOf->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
  form->addRow(QStringLiteral("Name:"), m_name);
  form->addRow(QStringLiteral("Symbol:"), m_ticker);
  form->addRow(QString(), m_manual);
  form->addRow(QStringLiteral("Manual price per share:"), m_price);
  form->addRow(QStringLiteral("Price as of:"), m_asOf);
  layout->addLayout(form);
  m_error = errorLabel(this);
  layout->addWidget(m_error);
  auto *box = buttons(this, QStringLiteral("Save"), true);
  layout->addWidget(box);
  connect(box, &QDialogButtonBox::accepted, this, [this] {
    Security out;
    const QString error = collect(&out);
    if (!error.isEmpty()) {
      setErrorText(m_error, error);
      return;
    }
    m_security = out;
    accept();
  });
  connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(m_ticker, &QLineEdit::textChanged, this, &HoldingDialog::updateManualState);
  connect(m_manual, &QCheckBox::toggled, this, &HoldingDialog::updateManualState);
  updateManualState();
  m_name->setFocus();
}

void HoldingDialog::updateManualState() {
  const bool noTicker = m_ticker->text().trimmed().isEmpty();
  if (noTicker)
    m_manual->setChecked(true);
  m_manual->setEnabled(!noTicker);
  m_manual->setToolTip(noTicker ? QStringLiteral("A holding without a ticker is always priced by hand.")
                                : QStringLiteral("Skip quote updates for this holding and use the price entered here."));
  const bool manual = m_manual->isChecked();
  m_price->setEnabled(manual);
  m_asOf->setEnabled(manual);
}

QString HoldingDialog::collect(Security *out) const {
  *out = m_security;
  out->name = m_name->text().trimmed();
  out->ticker = normalizeSymbol(m_ticker->text());
  out->manualPrice = m_manual->isChecked() || out->ticker.isEmpty();
  if (out->ticker.isEmpty() && out->name.isEmpty())
    return QStringLiteral("Enter a name for a holding without a ticker.");
  if (out->manualPrice) {
    const QString text = m_price->text().trimmed();
    if (text.isEmpty()) {
      out->manualPriceValue.reset();
    } else {
      const auto price = parsePriceE4(text);
      if (!price || *price <= 0)
        return QStringLiteral("Enter the manual price per share, for example 12.34.");
      const bool priceChanged = !m_security.manualPriceValue || *m_security.manualPriceValue != *price;
      out->manualPriceValue = *price;
      out->manualPriceAsOf = m_asOf->date();
      if (!out->manualPriceAsOf.isValid())
        return QStringLiteral("Enter the date of the manual price.");
      Q_UNUSED(priceChanged);
    }
  }
  return {};
}

HoldingsDialog::HoldingsDialog(Database &db, qint64 accountId, QWidget *parent)
    : QDialog(parent), m_db(db), m_accountId(accountId) {
  theme::apply(this);
  setObjectName(QStringLiteral("holdingsDialog"));
  setWindowTitle(QStringLiteral("Holdings"));
  setModal(true);
  resize(640, 360);
  auto *layout = new QVBoxLayout(this);
  m_table = new QTableWidget(0, 4, this);
  m_table->setObjectName(QStringLiteral("holdingsTable"));
  m_table->setHorizontalHeaderLabels({QStringLiteral("Holding"), QStringLiteral("Name"), QStringLiteral("Price"),
                                      QStringLiteral("Pricing")});
  m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_table->setSelectionMode(QAbstractItemView::SingleSelection);
  m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_table->verticalHeader()->hide();
  m_table->horizontalHeader()->setStretchLastSection(true);
  layout->addWidget(m_table);
  auto *row = new QHBoxLayout;
  m_edit = new QPushButton(QStringLiteral("&Edit Holding…"), this);
  m_edit->setObjectName(QStringLiteral("editHoldingButton"));
  auto *close = new QPushButton(QStringLiteral("Close"), this);
  row->addWidget(m_edit);
  row->addStretch();
  row->addWidget(close);
  layout->addLayout(row);
  connect(m_edit, &QPushButton::clicked, this, &HoldingsDialog::editSelected);
  connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int, int) { editSelected(); });
  connect(close, &QPushButton::clicked, this, &QDialog::accept);
  reload();
}

void HoldingsDialog::reload() {
  const qint64 previous = m_table->currentRow() >= 0 && m_table->item(m_table->currentRow(), 0)
                              ? m_table->item(m_table->currentRow(), 0)->data(Qt::UserRole).toLongLong()
                              : 0;
  m_table->setRowCount(0);
  const auto account = m_db.account(m_accountId);
  if (!account)
    return;
  QSet<qint64> seen;
  for (const BrokerageEntry &e : entriesFromOpening(*account, m_db.brokerageEntries(m_accountId))) {
    if (e.securityId <= 0 || seen.contains(e.securityId))
      continue;
    seen.insert(e.securityId);
    const auto s = m_db.security(e.securityId);
    if (!s)
      continue;
    const int r = m_table->rowCount();
    m_table->insertRow(r);
    auto *label = new QTableWidgetItem(s->label());
    label->setData(Qt::UserRole, s->id);
    m_table->setItem(r, 0, label);
    m_table->setItem(r, 1, new QTableWidgetItem(s->name));
    QString price;
    if (s->isManual())
      price = s->manualPriceValue ? formatPriceE4(*s->manualPriceValue) : QStringLiteral("—");
    auto *priceItem = new QTableWidgetItem(price);
    priceItem->setData(theme::kMoneyTextRole, true);
    m_table->setItem(r, 2, priceItem);
    QString pricing = QStringLiteral("Quote updates");
    if (s->isManual()) {
      pricing = QStringLiteral("Manual");
      if (s->manualPriceAsOf.isValid())
        pricing += QStringLiteral(", as of %1").arg(s->manualPriceAsOf.toString(Qt::ISODate));
    }
    m_table->setItem(r, 3, new QTableWidgetItem(pricing));
    if (s->id == previous)
      m_table->selectRow(r);
  }
  if (m_table->currentRow() < 0 && m_table->rowCount() > 0)
    m_table->selectRow(0);
  m_table->resizeColumnsToContents();
  // resizeColumnsToContents() measures with the text font; money cells can be
  // drawn in a different face, so widen the column if that face is wider.
  const int padding = 2 * theme::scaled(8) + 8;
  for (int c = 0; c < m_table->columnCount(); ++c) {
    int width = m_table->columnWidth(c);
    for (int r = 0; r < m_table->rowCount(); ++r) {
      const auto *item = m_table->item(r, c);
      if (theme::isMoneyCell(item))
        width = qMax(width, theme::moneyTextWidth(item->font().resolve(m_table->font()), item->text()) + padding);
    }
    m_table->setColumnWidth(c, width);
  }
  m_edit->setEnabled(m_table->rowCount() > 0);
}

void HoldingsDialog::editSelected() {
  const int r = m_table->currentRow();
  if (r < 0 || !m_table->item(r, 0))
    return;
  const auto s = m_db.security(m_table->item(r, 0)->data(Qt::UserRole).toLongLong());
  if (!s)
    return;
  HoldingDialog dialog(*s, this);
  if (dialog.exec() != QDialog::Accepted)
    return;
  if (!m_db.updateSecurity(dialog.security())) {
    QMessageBox::warning(this, QStringLiteral("Edit Holding"), m_db.lastError());
    return;
  }
  m_changed = true;
  reload();
}

} // namespace zledger
