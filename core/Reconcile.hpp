#pragma once

#include "Model.hpp"

#include <QDate>
#include <QDateTime>
#include <QVector>
#include <optional>

namespace zledger {

// The numbers of one bank or credit card reconcile, all integer cents.
// For a credit card every balance is an amount owed.
struct ReconcileStatus {
  std::optional<ReconcileRecord> last; // latest finished reconcile, if any
  Cents startingBalance = 0;           // last reconciled ending balance, or the opening balance
  Cents clearedBalance = 0;            // starting balance + cleared, not-yet-reconciled entries
  Cents statementBalance = 0;
  Cents difference = 0;                // statement ending balance - cleared balance
  bool statementEntered = false;
  bool canFinish = false;
  QString blockReason; // why Finish is disabled, empty when it is enabled
};

// Entries shown in the reconcile list: not reconciled, dated on or after the
// opening balance date and on or before the statement date, in register order.
QVector<BankEntry> reconcileCandidates(const Account &account, const QVector<BankEntry> &entries,
                                       QDate statementDate);

// Computes the reconcile numbers. statementBalance is empty until the user
// enters a valid amount.
ReconcileStatus reconcileStatus(const Account &account, const QVector<BankEntry> &entries,
                                const std::optional<ReconcileRecord> &last, QDate statementDate,
                                std::optional<Cents> statementBalance);

} // namespace zledger
