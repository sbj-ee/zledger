#include "HistoryDialogs.hpp"

#include "Money.hpp"
#include "Theme.hpp"

#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTimeZone>
#include <QVBoxLayout>

namespace zledger {
namespace {

QTableWidgetItem *ro(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
  auto *item = new QTableWidgetItem(text);
  item->setFlags(item->flags() & ~Qt::ItemIsEditable);
  item->setTextAlignment(align);
  return item;
}

// Sizes each column to its widest cell, leaving one column to stretch.
void fitColumns(QTableWidget *table, int stretch) {
  const QFontMetrics fm(table->font());
  const int padding = 2 * theme::scaled(8) + 8;
  for (int c = 0; c < table->columnCount(); ++c) {
    if (c == stretch)
      continue;
    int width = fm.horizontalAdvance(table->horizontalHeaderItem(c)->text());
    for (int r = 0; r < table->rowCount(); ++r) {
      const QString text = table->item(r, c) ? table->item(r, c)->text() : QString();
      const auto *item = table->item(r, c);
      const bool moneyCell = theme::isMoneyCell(item);
      for (const QString &line : text.split(QLatin1Char('\n')))
        width = qMax(width, moneyCell ? theme::moneyTextWidth(table->font(), line) : fm.horizontalAdvance(line));
    }
    table->setColumnWidth(c, width + padding);
  }
  table->horizontalHeader()->setSectionResizeMode(stretch, QHeaderView::Stretch);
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

QString localTime(const QDateTime &utc) {
  return utc.toTimeZone(QTimeZone::systemTimeZone()).toString(QStringLiteral("yyyy-MM-dd h:mm AP"));
}

QString text(const QJsonObject &o, const char *key) { return o.value(QLatin1String(key)).toString(); }

QString centsText(const QJsonValue &v) {
  return v.isDouble() ? formatCents(static_cast<Cents>(v.toInteger())) : QStringLiteral("(none)");
}

QString flagText(const QJsonObject &o) {
  if (o.value(QStringLiteral("reconciled")).toBool())
    return QStringLiteral("R (reconciled)");
  if (o.value(QStringLiteral("cleared")).toBool())
    return QStringLiteral("c (cleared)");
  return QStringLiteral("blank (not cleared)");
}

struct Field {
  QString label;
  QString value;
};

bool isCardSnapshot(EntryKind kind, const QJsonObject &o) {
  return kind == EntryKind::Bank && o.value(QStringLiteral("account_type")).toString() == QLatin1String("credit_card");
}

// "Charge $12.34", "Payment $50.00": the card entry kind and its positive amount.
QString cardAmount(const QJsonObject &o) {
  const QJsonValue v = o.value(QStringLiteral("amount_cents"));
  if (!v.isDouble())
    return QStringLiteral("(none)");
  const Cents amount = static_cast<Cents>(v.toInteger());
  return creditCardKindLabel(text(o, "type")) + QLatin1Char(' ') + formatCents(amount < 0 ? -amount : amount);
}

QVector<Field> fields(EntryKind kind, const QJsonObject &o) {
  QVector<Field> f;
  if (isCardSnapshot(kind, o)) {
    f.append({QStringLiteral("Date"), text(o, "date")});
    f.append({QStringLiteral("Type"), creditCardKindLabel(text(o, "type"))});
    f.append({QStringLiteral("Number"), text(o, "number")});
    f.append({QStringLiteral("Payee/Description"), text(o, "description")});
    const QJsonValue v = o.value(QStringLiteral("amount_cents"));
    const Cents amount = static_cast<Cents>(v.toInteger());
    f.append({QStringLiteral("Amount"), v.isDouble() ? formatCents(amount < 0 ? -amount : amount)
                                                     : QStringLiteral("(none)")});
    f.append({QStringLiteral("Category"), text(o, "category")});
    f.append({QStringLiteral("C"), flagText(o)});
    const QJsonValue t = o.value(QStringLiteral("transfer_id"));
    f.append({QStringLiteral("Transfer link"), t.isDouble() ? QString::number(static_cast<qint64>(t.toInteger()))
                                                            : QStringLiteral("(none)")});
    f.append({QStringLiteral("Notes"), text(o, "notes")});
    return f;
  }
  f.append({QStringLiteral("Date"), text(o, "date")});
  f.append({QStringLiteral("Type"), text(o, "type")});
  if (kind == EntryKind::Bank) {
    f.append({QStringLiteral("Number"), text(o, "number")});
    f.append({QStringLiteral("Description"), text(o, "description")});
    f.append({QStringLiteral("Amount"), centsText(o.value(QStringLiteral("amount_cents")))});
    f.append({QStringLiteral("Category"), text(o, "category")});
    f.append({QStringLiteral("C"), flagText(o)});
    const QJsonValue t = o.value(QStringLiteral("transfer_id"));
    f.append({QStringLiteral("Transfer link"), t.isDouble() ? QString::number(static_cast<qint64>(t.toInteger()))
                                                            : QStringLiteral("(none)")});
  } else {
    f.append({QStringLiteral("Description"), text(o, "description")});
    const QString symbol = text(o, "symbol");
    f.append({QStringLiteral("Symbol"), symbol.isEmpty() ? text(o, "holding_name") : symbol});
    f.append({QStringLiteral("Shares"), formatSharesE6(static_cast<SharesE6>(o.value(QStringLiteral("shares_e6")).toInteger()))});
    const QJsonValue p = o.value(QStringLiteral("price_e4"));
    f.append({QStringLiteral("Price"), p.isDouble() ? formatPriceE4(static_cast<PriceE4>(p.toInteger()))
                                                    : QStringLiteral("(none)")});
    f.append({QStringLiteral("Cost basis"), centsText(o.value(QStringLiteral("cost_basis_cents")))});
    f.append({QStringLiteral("Fees"), centsText(o.value(QStringLiteral("fees_cents")))});
    f.append({QStringLiteral("Cash amount"), centsText(o.value(QStringLiteral("cash_amount_cents")))});
  }
  f.append({QStringLiteral("Notes"), text(o, "notes")});
  return f;
}

QString shown(const QString &v) { return v.isEmpty() ? QStringLiteral("(blank)") : v; }

// The cash effect of a brokerage entry, as the register's running balance
// counts it.
std::optional<Cents> brokerageCashEffect(const QJsonObject &o) {
  const QJsonValue cash = o.value(QStringLiteral("cash_amount_cents"));
  if (cash.isDouble())
    return static_cast<Cents>(cash.toInteger());
  const QString type = text(o, "type");
  const Cents cost = static_cast<Cents>(o.value(QStringLiteral("cost_basis_cents")).toInteger());
  const Cents fees = static_cast<Cents>(o.value(QStringLiteral("fees_cents")).toInteger());
  if (type == QLatin1String("buy") || type == QLatin1String("fee"))
    return -(cost + fees);
  if (type == QLatin1String("sell"))
    return cost - fees;
  if (type == QLatin1String("div") || type == QLatin1String("interest"))
    return cost;
  return std::nullopt;
}

// rows: oldest first. current: the entry as it is now, if it still exists.
void fillHistory(QTableWidget *table, EntryKind kind, const QVector<EntryHistoryRecord> &rows,
                 const std::optional<QJsonObject> &current) {
  QVector<QJsonObject> after;
  for (int i = 0; i < rows.size(); ++i) {
    if (i + 1 < rows.size())
      after.append(rows.at(i + 1).snapshot);
    else
      after.append(current.value_or(QJsonObject()));
  }
  int out = 0;
  for (int i = rows.size() - 1; i >= 0; --i) {
    const auto &r = rows.at(i);
    QStringList lines;
    const auto before = fields(kind, r.snapshot);
    if (r.deleted) {
      for (const auto &f : before)
        lines << QStringLiteral("%1: %2").arg(f.label, shown(f.value));
    } else {
      const auto next = fields(kind, after.at(i));
      for (int k = 0; k < before.size() && k < next.size(); ++k) {
        // Cleared and reconciled marks are kept in snapshots but are not edits.
        if (!r.deleted && kind == EntryKind::Bank && before.at(k).label == QLatin1String("C"))
          continue;
        if (before.at(k).value != next.at(k).value)
          lines << QStringLiteral("%1: %2 → %3")
                       .arg(before.at(k).label, shown(before.at(k).value), shown(next.at(k).value));
      }
      if (lines.isEmpty())
        lines << QStringLiteral("(no field differences)");
    }
    table->insertRow(out);
    table->setItem(out, 0, ro(localTime(r.changedAt), Qt::AlignLeft | Qt::AlignTop));
    table->setItem(out, 1, ro(r.deleted ? QStringLiteral("Deleted") : QStringLiteral("Edited"),
                              Qt::AlignLeft | Qt::AlignTop));
    auto *details = ro(lines.join(QLatin1Char('\n')), Qt::AlignLeft | Qt::AlignTop);
    details->setToolTip(QStringLiteral("<qt>") + lines.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")) + QStringLiteral("</qt>"));
    table->setItem(out, 2, details);
    ++out;
  }
  const int lineHeight = table->verticalHeader()->defaultSectionSize();
  for (int r = 0; r < table->rowCount(); ++r) {
    const int lines = table->item(r, 2)->text().count(QLatin1Char('\n')) + 1;
    table->setRowHeight(r, lines * lineHeight + (lines > 1 ? theme::scaled(4) : 0));
  }
}

void historyDialog(QWidget *parent, EntryKind kind, const QString &title, const QVector<EntryHistoryRecord> &rows,
                   const std::optional<QJsonObject> &current) {
  QDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("entryHistoryDialog"));
  dialog.setWindowTitle(title);
  theme::apply(&dialog);
  auto *layout = new QVBoxLayout(&dialog);
  auto *table = listTable({QStringLiteral("When"), QStringLiteral("Change"), QStringLiteral("Details")}, &dialog);
  table->setObjectName(QStringLiteral("entryHistory"));
  table->setWordWrap(true);
  fillHistory(table, kind, rows, current);
  layout->addWidget(table, 1);
  auto *note = new QLabel(&dialog);
  note->setObjectName(QStringLiteral("entryHistoryNote"));
  note->setWordWrap(true);
  if (rows.isEmpty())
    note->setText(QStringLiteral("No changes recorded."));
  else
    note->setText(QStringLiteral("%1 recorded %2, newest first. Times are local. Cleared and reconciled "
                                 "ticks are not recorded as edits.")
                      .arg(rows.size())
                      .arg(rows.size() == 1 ? QStringLiteral("change") : QStringLiteral("changes")));
  layout->addWidget(note);
  auto *box = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
  QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  layout->addWidget(box);
  fitColumns(table, 2);
  // Size the dialog first so the stretched Details column has its final
  // width before row heights are measured for wrapped text.
  dialog.resize(theme::scaled(900), theme::scaled(420));
  layout->activate();
  const int lineHeight = table->verticalHeader()->defaultSectionSize();
  for (int r = 0; r < table->rowCount(); ++r) {
    const int lines = table->item(r, 2)->text().count(QLatin1Char('\n')) + 1;
    table->setRowHeight(r, lines * lineHeight + (lines > 1 ? theme::scaled(4) : 0));
  }
  dialog.resize(theme::scaled(900), theme::scaled(420));
  dialog.exec();
}

QString entryLabel(EntryKind kind, const QJsonObject &o) {
  QString label = text(o, "date");
  const QString d = text(o, "description");
  if (!d.isEmpty())
    label += QStringLiteral(" ") + d;
  if (isCardSnapshot(kind, o))
    label += QStringLiteral(" ") + cardAmount(o);
  else if (kind == EntryKind::Bank)
    label += QStringLiteral(" ") + centsText(o.value(QStringLiteral("amount_cents")));
  return label;
}

} // namespace

void showEntryHistory(QWidget *parent, Database &db, EntryKind kind, qint64 entryId) {
  const auto rows = db.liveEntryHistory(kind, entryId);
  std::optional<QJsonObject> current;
  QString label;
  if (kind == EntryKind::Bank) {
    if (const auto e = db.bankEntry(entryId)) {
      QJsonObject o;
      o.insert(QStringLiteral("date"), e->date.toString(Qt::ISODate));
      o.insert(QStringLiteral("type"), e->type);
      o.insert(QStringLiteral("number"), e->number);
      o.insert(QStringLiteral("description"), e->description);
      o.insert(QStringLiteral("amount_cents"), e->amount);
      o.insert(QStringLiteral("cleared"), e->cleared);
      o.insert(QStringLiteral("reconciled"), e->reconciled);
      o.insert(QStringLiteral("notes"), e->notes);
      o.insert(QStringLiteral("category"), e->category);
      o.insert(QStringLiteral("transfer_id"), e->transferId ? QJsonValue(*e->transferId) : QJsonValue());
      const auto a = db.account(e->accountId);
      if (a && isCreditCard(a->type))
        o.insert(QStringLiteral("account_type"), accountTypeName(a->type));
      current = o;
    }
  } else if (const auto e = db.brokerageEntry(entryId)) {
    QJsonObject o;
    o.insert(QStringLiteral("date"), e->date.toString(Qt::ISODate));
    o.insert(QStringLiteral("type"), e->type);
    o.insert(QStringLiteral("description"), e->description);
    o.insert(QStringLiteral("symbol"), e->symbol);
    o.insert(QStringLiteral("holding_name"), e->holdingName);
    o.insert(QStringLiteral("shares_e6"), e->shares);
    o.insert(QStringLiteral("price_e4"), e->pricePerShare ? QJsonValue(*e->pricePerShare) : QJsonValue());
    o.insert(QStringLiteral("cost_basis_cents"), e->costBasis);
    o.insert(QStringLiteral("fees_cents"), e->fees);
    o.insert(QStringLiteral("cash_amount_cents"), e->cashAmount ? QJsonValue(*e->cashAmount) : QJsonValue());
    o.insert(QStringLiteral("notes"), e->notes);
    current = o;
  }
  if (current)
    label = entryLabel(kind, *current);
  historyDialog(parent, kind, QStringLiteral("Entry History — %1").arg(label), rows, current);
}

void showDeletedEntryHistory(QWidget *parent, Database &db, const EntryHistoryRecord &deleted) {
  const auto rows = db.entryHistoryForLife(deleted);
  historyDialog(parent, deleted.kind,
                QStringLiteral("Entry History — deleted %1").arg(entryLabel(deleted.kind, deleted.snapshot)), rows,
                std::nullopt);
}

void showDeletedEntries(QWidget *parent, Database &db, qint64 accountId) {
  const auto account = db.account(accountId);
  if (!account)
    return;
  QDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("deletedEntriesDialog"));
  dialog.setWindowTitle(QStringLiteral("Deleted Entries — %1").arg(account->name));
  theme::apply(&dialog);
  auto *layout = new QVBoxLayout(&dialog);
  const bool bank = account->type == AccountType::Bank;
  auto *table = listTable({QStringLiteral("Date"), QStringLiteral("Description"), QStringLiteral("Amount"),
                           QStringLiteral("Deleted")},
                          &dialog);
  table->setObjectName(QStringLiteral("deletedEntries"));
  const auto rows = db.deletedEntries(accountId);
  for (int i = 0; i < rows.size(); ++i) {
    const auto &r = rows.at(i);
    table->insertRow(i);
    auto *date = ro(text(r.snapshot, "date"));
    date->setData(Qt::UserRole, i);
    table->setItem(i, 0, date);
    table->setItem(i, 1, ro(text(r.snapshot, "description")));
    QString amount;
    if (isCardSnapshot(r.kind, r.snapshot)) {
      amount = cardAmount(r.snapshot);
    } else if (r.kind == EntryKind::Bank) {
      amount = centsText(r.snapshot.value(QStringLiteral("amount_cents")));
    } else if (const auto cash = brokerageCashEffect(r.snapshot)) {
      amount = formatCents(*cash);
    }
    auto *amountItem = ro(amount, Qt::AlignRight | Qt::AlignVCenter);
    amountItem->setData(theme::kMoneyTextRole, true);
    table->setItem(i, 2, amountItem);
    table->setItem(i, 3, ro(localTime(r.changedAt)));
  }
  Q_UNUSED(bank);
  layout->addWidget(table, 1);
  auto *note = new QLabel(rows.isEmpty() ? QStringLiteral("No deleted entries are recorded for this account.")
                                         : QStringLiteral("%1 deleted %2, newest first. Deleted entries stay "
                                                          "on record and are not counted in balances.")
                                               .arg(rows.size())
                                               .arg(rows.size() == 1 ? QStringLiteral("entry")
                                                                     : QStringLiteral("entries")),
                          &dialog);
  note->setObjectName(QStringLiteral("deletedEntriesNote"));
  note->setWordWrap(true);
  layout->addWidget(note);
  auto *box = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
  auto *history = box->addButton(QStringLiteral("History…"), QDialogButtonBox::ActionRole);
  history->setObjectName(QStringLiteral("deletedEntryHistoryButton"));
  history->setEnabled(!rows.isEmpty());
  QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(history, &QPushButton::clicked, &dialog, [&] {
    const int row = table->currentRow();
    if (row < 0 || row >= rows.size())
      return;
    showDeletedEntryHistory(&dialog, db, rows.at(row));
  });
  layout->addWidget(box);
  if (!rows.isEmpty())
    table->setCurrentCell(0, 0);
  fitColumns(table, 1);
  dialog.resize(theme::scaled(720), theme::scaled(380));
  dialog.exec();
}

} // namespace zledger
