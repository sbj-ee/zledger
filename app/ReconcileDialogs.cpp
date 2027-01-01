#include "ReconcileDialogs.hpp"

#include "Money.hpp"
#include "Reconcile.hpp"
#include "Theme.hpp"

#include <QDateEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace zledger {
namespace {

constexpr int kEntryIdRole = Qt::UserRole + 20;

QTableWidgetItem *ro(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
  auto *item = new QTableWidgetItem(text);
  item->setFlags(item->flags() & ~Qt::ItemIsEditable);
  item->setTextAlignment(align);
  return item;
}

QTableWidgetItem *money(Cents amount) {
  auto *item = ro(formatCents(amount), Qt::AlignRight | Qt::AlignVCenter);
  item->setData(theme::kAmountRole, amount);
  item->setForeground(theme::ink(amount));
  return item;
}

QTableWidget *listTable(const QStringList &headers, QWidget *parent) {
  auto *t = theme::createTable(headers, parent);
  t->setEditTriggers(QAbstractItemView::NoEditTriggers);
  t->setSelectionBehavior(QAbstractItemView::SelectRows);
  t->setSelectionMode(QAbstractItemView::SingleSelection);
  t->horizontalHeader()->setStretchLastSection(true);
  t->verticalHeader()->setVisible(false);
  return t;
}

QLabel *amountLabel(QWidget *parent, const char *name) {
  auto *label = new QLabel(parent);
  label->setObjectName(QLatin1String(name));
  label->setTextFormat(Qt::RichText);
  label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  theme::applyMoneyFont(label);
  return label;
}

class ReconcileDialog : public QDialog {
public:
  ReconcileDialog(Database &db, const Account &account, QWidget *parent)
      : QDialog(parent), m_db(db), m_account(account) {
    setObjectName(QStringLiteral("reconcileDialog"));
    setWindowTitle(QStringLiteral("Reconcile %1").arg(account.name));
    theme::apply(this);
    auto *layout = new QVBoxLayout(this);

    auto *intro = new QLabel(QStringLiteral("Compare each entry with the statement and tick it when it has cleared. "
                                            "Finish is available only when the difference is $0.00."),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto *form = new QFormLayout;
    m_date = new QDateEdit(this);
    m_date->setObjectName(QStringLiteral("reconcileStatementDate"));
    m_date->setCalendarPopup(true);
    m_date->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    m_date->setDate(QDate::currentDate());
    form->addRow(QStringLiteral("Statement date:"), m_date);
    m_ending = new QLineEdit(this);
    theme::applyMoneyFont(m_ending);
    m_ending->setObjectName(QStringLiteral("reconcileStatementBalance"));
    m_ending->setPlaceholderText(QStringLiteral("Statement ending balance"));
    m_ending->setAlignment(Qt::AlignRight);
    form->addRow(QStringLiteral("Statement ending balance:"), m_ending);
    layout->addLayout(form);

    const bool card = isCreditCard(account.type);
    if (card) {
      intro->setText(QStringLiteral("Compare each entry with the card statement and tick it when it has cleared. "
                                    "Enter the statement balance owed as a positive amount (negative if the card "
                                    "has a credit balance). Charges, fees and interest increase the amount owed; "
                                    "payments and refunds decrease it. Finish is available only when the difference is $0.00."));
      m_ending->setPlaceholderText(QStringLiteral("Statement balance owed"));
      if (auto *label = qobject_cast<QLabel *>(form->labelForField(m_ending)))
        label->setText(QStringLiteral("Statement balance owed:"));
    }
    m_table = card ? listTable({QStringLiteral("Cleared"), QStringLiteral("Date"), QStringLiteral("Type"),
                                QStringLiteral("Payee/Description"), QStringLiteral("Change in amount owed")},
                               this)
                   : listTable({QStringLiteral("Cleared"), QStringLiteral("Date"), QStringLiteral("Number"),
                                QStringLiteral("Description"), QStringLiteral("Amount")},
                               this);
    m_table->setObjectName(QStringLiteral("reconcileEntries"));
    layout->addWidget(m_table, 1);

    auto *totals = new QFormLayout;
    m_starting = amountLabel(this, "reconcileStarting");
    m_cleared = amountLabel(this, "reconcileCleared");
    m_statement = amountLabel(this, "reconcileStatement");
    m_difference = amountLabel(this, "reconcileDifference");
    m_startingLabel = new QLabel(QStringLiteral("Starting reconciled balance:"), this);
    totals->addRow(m_startingLabel, m_starting);
    totals->addRow(card ? QStringLiteral("Cleared balance owed:") : QStringLiteral("Cleared balance:"), m_cleared);
    totals->addRow(card ? QStringLiteral("Statement balance owed:") : QStringLiteral("Statement ending balance:"), m_statement);
    totals->addRow(QStringLiteral("Difference:"), m_difference);
    auto *totalsRow = new QHBoxLayout;
    totalsRow->addStretch(1);
    totalsRow->addLayout(totals);
    layout->addLayout(totalsRow);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("reconcileStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    layout->addWidget(m_status);

    auto *box = new QDialogButtonBox(this);
    m_finish = box->addButton(QStringLiteral("Finish"), QDialogButtonBox::AcceptRole);
    m_finish->setObjectName(QStringLiteral("reconcileFinish"));
    m_finish->setAutoDefault(false);
    auto *close = box->addButton(QStringLiteral("Close"), QDialogButtonBox::RejectRole);
    close->setObjectName(QStringLiteral("reconcileClose"));
    close->setToolTip(QStringLiteral("Close without reconciling. Cleared ticks are kept."));
    layout->addWidget(box);
    connect(m_finish, &QPushButton::clicked, this, &ReconcileDialog::finish);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);

    connect(m_date, &QDateEdit::dateChanged, this, [this] { reload(); });
    connect(m_ending, &QLineEdit::textChanged, this, [this] { updateTotals(); });
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) { tickChanged(item); });

    reload();
    resize(theme::scaled(760), theme::scaled(560));
  }

  bool finished() const { return m_finished; }

private:
  void reload() {
    m_loading = true;
    const QDate statementDate = m_date->date();
    const auto entries = reconcileCandidates(m_account, m_db.bankEntries(m_account.id), statementDate);
    m_table->setRowCount(0);
    for (int i = 0; i < entries.size(); ++i) {
      const auto &e = entries.at(i);
      m_table->insertRow(i);
      auto *check = new QTableWidgetItem;
      check->setFlags((check->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
      check->setCheckState(e.cleared ? Qt::Checked : Qt::Unchecked);
      check->setTextAlignment(Qt::AlignCenter);
      check->setData(kEntryIdRole, e.id);
      m_table->setItem(i, 0, check);
      m_table->setItem(i, 1, ro(e.date.toString(Qt::ISODate)));
      m_table->setItem(i, 2, ro(isCreditCard(m_account.type) ? creditCardKindLabel(e.type) : e.number));
      m_table->setItem(i, 3, ro(e.description));
      m_table->setItem(i, 4, money(e.amount));
    }
    m_loading = false;
    theme::fitRegisterColumns(m_table, 3);
    // fitRegisterColumns() installs a new header, which stays hidden when the
    // table is not visible yet, as in this dialog built before it is shown.
    m_table->horizontalHeader()->show();
    updateTotals();
  }

  void tickChanged(QTableWidgetItem *item) {
    if (m_loading || !item || item->column() != 0)
      return;
    const qint64 id = item->data(kEntryIdRole).toLongLong();
    // Ticks are saved as they are made, so closing keeps them.
    if (!m_db.setBankEntryCleared(id, item->checkState() == Qt::Checked))
      m_status->setText(m_db.lastError());
    updateTotals();
  }

  std::optional<Cents> enteredBalance(bool *invalid) const {
    const QString text = m_ending->text().trimmed();
    *invalid = false;
    if (text.isEmpty())
      return std::nullopt;
    const auto value = parseCents(text);
    if (!value)
      *invalid = true;
    return value;
  }

  void updateTotals() {
    bool invalid = false;
    const auto statement = enteredBalance(&invalid);
    const auto status = reconcileStatus(m_account, m_db.bankEntries(m_account.id), m_db.lastReconcile(m_account.id),
                                        m_date->date(), statement);
    if (m_startingLabel)
      m_startingLabel->setText(status.last ? QStringLiteral("Starting reconciled balance (%1):")
                                                 .arg(status.last->statementDate.toString(Qt::ISODate))
                                           : QStringLiteral("Starting reconciled balance (opening):"));
    if (isCreditCard(m_account.type)) {
      m_startingLabel->setText(status.last ? QStringLiteral("Starting reconciled balance owed (%1):")
                                                 .arg(status.last->statementDate.toString(Qt::ISODate))
                                           : QStringLiteral("Starting reconciled balance owed (opening):"));
      m_starting->setText(formatOwed(status.startingBalance).toHtmlEscaped());
      m_cleared->setText(formatOwed(status.clearedBalance).toHtmlEscaped());
      m_statement->setText(statement ? formatOwed(*statement).toHtmlEscaped() : QStringLiteral("—"));
    } else {
      m_starting->setText(theme::amountHtml(status.startingBalance));
      m_cleared->setText(theme::amountHtml(status.clearedBalance));
      m_statement->setText(statement ? theme::amountHtml(*statement) : QStringLiteral("—"));
    }
    m_difference->setText(statement ? theme::amountHtml(status.difference) : QStringLiteral("—"));
    if (invalid)
      m_status->setText(QStringLiteral("Enter the statement ending balance in dollars and cents, such as 1234.56."));
    else
      m_status->setText(status.canFinish ? QStringLiteral("The difference is $0.00. Choose Finish to mark the ticked entries reconciled.")
                                         : status.blockReason);
    m_finish->setEnabled(status.canFinish && !invalid);
  }

  void finish() {
    bool invalid = false;
    const auto statement = enteredBalance(&invalid);
    const auto entries = m_db.bankEntries(m_account.id);
    const auto status = reconcileStatus(m_account, entries, m_db.lastReconcile(m_account.id), m_date->date(), statement);
    if (!status.canFinish || invalid) {
      updateTotals();
      return;
    }
    QVector<qint64> ids;
    for (const auto &e : reconcileCandidates(m_account, entries, m_date->date()))
      if (e.cleared)
        ids.append(e.id);
    if (!m_db.finishReconcile(m_account.id, m_date->date(), *statement, ids)) {
      m_status->setText(m_db.lastError());
      return;
    }
    m_finished = true;
    accept();
  }

  Database &m_db;
  Account m_account;
  QDateEdit *m_date = nullptr;
  QLineEdit *m_ending = nullptr;
  QTableWidget *m_table = nullptr;
  QLabel *m_starting = nullptr;
  QLabel *m_startingLabel = nullptr;
  QLabel *m_cleared = nullptr;
  QLabel *m_statement = nullptr;
  QLabel *m_difference = nullptr;
  QLabel *m_status = nullptr;
  QPushButton *m_finish = nullptr;
  bool m_loading = false;
  bool m_finished = false;
};

} // namespace

bool runReconcileDialog(QWidget *parent, Database &db, qint64 accountId) {
  const auto account = db.account(accountId);
  if (!account)
    return false;
  ReconcileDialog dialog(db, *account, parent);
  dialog.exec();
  return dialog.finished();
}

void showReconcileHistory(QWidget *parent, Database &db, qint64 accountId) {
  const auto account = db.account(accountId);
  if (!account)
    return;
  QDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("reconcileHistoryDialog"));
  dialog.setWindowTitle(QStringLiteral("Reconcile History — %1").arg(account->name));
  theme::apply(&dialog);
  auto *layout = new QVBoxLayout(&dialog);
  const bool card = isCreditCard(account->type);
  auto *table = listTable({QStringLiteral("Statement date"),
                           card ? QStringLiteral("Ending balance owed") : QStringLiteral("Ending balance"),
                           QStringLiteral("Finished")},
                          &dialog);
  table->setObjectName(QStringLiteral("reconcileHistory"));
  const auto history = db.reconcileHistory(accountId);
  for (int i = 0; i < history.size(); ++i) {
    const auto &r = history.at(i);
    table->insertRow(i);
    table->setItem(i, 0, ro(r.statementDate.toString(Qt::ISODate)));
    auto *ending = card ? ro(formatOwed(r.endingBalance), Qt::AlignRight | Qt::AlignVCenter)
                        : money(r.endingBalance);
    ending->setData(theme::kMoneyTextRole, true);
    table->setItem(i, 1, ending);
    table->setItem(i, 2, ro(r.finishedAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd h:mm AP"))));
  }
  layout->addWidget(table, 1);
  auto *note = new QLabel(history.isEmpty() ? QStringLiteral("No reconciles have been finished for this account.")
                                           : QStringLiteral("%1 finished %2.")
                                                 .arg(history.size())
                                                 .arg(history.size() == 1 ? QStringLiteral("reconcile")
                                                                          : QStringLiteral("reconciles")),
                          &dialog);
  note->setObjectName(QStringLiteral("reconcileHistoryNote"));
  layout->addWidget(note);
  auto *box = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
  QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  layout->addWidget(box);
  theme::fitRegisterColumns(table, 2);
  dialog.resize(theme::scaled(560), theme::scaled(380));
  dialog.exec();
}

} // namespace zledger
