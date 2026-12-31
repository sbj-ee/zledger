#pragma once

#include "Database.hpp"

#include <optional>

class QWidget;

namespace zledger {

// Entry > History… or the register right-click menu: the recorded edits of
// one entry that still exists, newest first.
void showEntryHistory(QWidget *parent, Database &db, EntryKind kind, qint64 entryId);

// History of a deleted entry, from Account > Deleted Entries….
void showDeletedEntryHistory(QWidget *parent, Database &db, const EntryHistoryRecord &deleted);

// Account > Deleted Entries…: the account's deleted entries, read-only.
void showDeletedEntries(QWidget *parent, Database &db, qint64 accountId);

} // namespace zledger
