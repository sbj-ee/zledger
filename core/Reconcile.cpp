#include "Reconcile.hpp"

#include "Money.hpp"

namespace zledger {

QVector<BankEntry> reconcileCandidates(const Account &account, const QVector<BankEntry> &entries,
                                       QDate statementDate) {
  QVector<BankEntry> out;
  for (const auto &e : entries) {
    if (e.reconciled || beforeOpening(account, e.date))
      continue;
    if (statementDate.isValid() && e.date > statementDate)
      continue;
    out.append(e);
  }
  return out;
}

ReconcileStatus reconcileStatus(const Account &account, const QVector<BankEntry> &entries,
                                const std::optional<ReconcileRecord> &last, QDate statementDate,
                                std::optional<Cents> statementBalance) {
  ReconcileStatus s;
  s.last = last;
  s.startingBalance = last ? last->endingBalance : account.startingBalance;
  if (!last) {
    // Entries reconciled by hand before reconcile history existed still count
    // toward the starting reconciled balance.
    for (const auto &e : entries) {
      if (!e.reconciled || beforeOpening(account, e.date))
        continue;
      if (statementDate.isValid() && e.date > statementDate)
        continue;
      s.startingBalance += e.amount;
    }
  }
  s.clearedBalance = s.startingBalance;
  for (const auto &e : reconcileCandidates(account, entries, statementDate))
    if (e.cleared)
      s.clearedBalance += e.amount;

  if (statementBalance) {
    s.statementEntered = true;
    s.statementBalance = *statementBalance;
    s.difference = s.statementBalance - s.clearedBalance;
  }

  if (!usesBankEntries(account.type))
    s.blockReason = QStringLiteral("Reconcile is available for bank and credit card accounts only.");
  else if (!statementDate.isValid())
    s.blockReason = QStringLiteral("Enter the statement date.");
  else if (account.openingDate.isValid() && statementDate < account.openingDate)
    s.blockReason = QStringLiteral("The statement date is before the opening balance date (%1).")
                        .arg(account.openingDate.toString(Qt::ISODate));
  else if (last && statementDate <= last->statementDate)
    s.blockReason = QStringLiteral("The statement date must be after the last reconciled statement (%1).")
                        .arg(last->statementDate.toString(Qt::ISODate));
  else if (!s.statementEntered)
    s.blockReason = QStringLiteral("Enter the statement ending balance.");
  else if (s.difference != 0)
    s.blockReason = QStringLiteral("The difference must be $0.00 to finish.");
  s.canFinish = s.blockReason.isEmpty();
  return s;
}

} // namespace zledger
