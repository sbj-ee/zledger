#pragma once

#include "Database.hpp"

class QWidget;

namespace zledger {

// Account > Reconcile…: statement date and ending balance, a checkbox for each
// not-yet-reconciled entry on or before the statement date, and the live
// starting, cleared, statement, and difference amounts. Finish is enabled only
// when the difference is exactly $0.00. Returns true if the reconcile finished.
bool runReconcileDialog(QWidget *parent, Database &db, qint64 accountId);

// Account > Reconcile History…: finished reconciles for one account.
void showReconcileHistory(QWidget *parent, Database &db, qint64 accountId);

} // namespace zledger
