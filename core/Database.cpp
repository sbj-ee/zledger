#include "Database.hpp"

#include <QDir>
#include <QTimer>
#include <QSqlError>
#include <QMetaType>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>
#include <QVariant>
#include <QDateTime>
#include <QTimeZone>
#include <QJsonDocument>
#include <QJsonObject>

namespace zledger {
namespace {

bool ensureTransfer(QSqlDatabase &db, const std::optional<qint64> &id, QString *error);

#include <QJsonObject>
QJsonObject bankSnapshot(const BankEntry &e);
QJsonObject brokerageSnapshot(const BrokerageEntry &e);
bool sameBankContent(const BankEntry &a, const BankEntry &b);
bool sameBrokerageContent(const BrokerageEntry &a, const BrokerageEntry &b);

Account readAccount(const QSqlQuery &q) {
  Account a;
  a.id = q.value(0).toLongLong();
  a.name = q.value(1).toString();
  a.type = accountTypeFromName(q.value(2).toString());
  a.startingBalance = q.value(3).toLongLong();
  a.sortOrder = q.value(4).toInt();
  a.openingDate = QDate::fromString(q.value(5).toString(), Qt::ISODate);
  return a;
}

QDate readDate(const QVariant &v) { return QDate::fromString(v.toString(), Qt::ISODate); }

// Schema version 1. Money columns are INTEGER cents, prices INTEGER 1e-4,
// shares INTEGER 1e-6. Dates are ISO-8601 text (YYYY-MM-DD); timestamps are
// Unix seconds UTC.
const char *const kSchemaV1[] = {
    "CREATE TABLE accounts ("
    "  id INTEGER PRIMARY KEY,"
    "  name TEXT NOT NULL,"
    "  type TEXT NOT NULL CHECK (type IN ('bank', 'brokerage')),"
    "  starting_balance_cents INTEGER NOT NULL DEFAULT 0,"
    "  sort_order INTEGER NOT NULL DEFAULT 0,"
    "  created_at INTEGER NOT NULL DEFAULT (unixepoch()))",

    "CREATE TABLE bank_entries ("
    "  id INTEGER PRIMARY KEY,"
    "  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,"
    "  entry_date TEXT NOT NULL,"
    "  type TEXT NOT NULL DEFAULT '',"
    "  number TEXT NOT NULL DEFAULT '',"
    "  description TEXT NOT NULL DEFAULT '',"
    "  amount_cents INTEGER NOT NULL,"
    "  cleared INTEGER NOT NULL DEFAULT 0 CHECK (cleared IN (0, 1)),"
    "  reconciled INTEGER NOT NULL DEFAULT 0 CHECK (reconciled IN (0, 1)),"
    "  notes TEXT NOT NULL DEFAULT '',"
    // Proposals (Chief of Staff): category and linked transfers.
    "  category TEXT NOT NULL DEFAULT '',"
    "  transfer_id INTEGER REFERENCES transfers(id) ON DELETE SET NULL)",
    "CREATE INDEX bank_entries_account_date ON bank_entries(account_id, entry_date, id)",

    // Proposal: one row per linked transfer between two accounts.
    "CREATE TABLE transfers ("
    "  id INTEGER PRIMARY KEY,"
    "  created_at INTEGER NOT NULL DEFAULT (unixepoch()))",

    "CREATE TABLE brokerage_entries ("
    "  id INTEGER PRIMARY KEY,"
    "  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,"
    "  entry_date TEXT NOT NULL,"
    "  type TEXT NOT NULL CHECK (type IN ('buy', 'sell', 'div',"
    "    'interest', 'reinvest', 'split', 'transfer_in', 'transfer_out', 'fee')),"
    "  description TEXT NOT NULL DEFAULT '',"
    "  symbol TEXT NOT NULL DEFAULT '',"
    "  shares_e6 INTEGER NOT NULL DEFAULT 0,"
    "  cost_basis_cents INTEGER NOT NULL DEFAULT 0,"
    "  notes TEXT NOT NULL DEFAULT '',"
    // Proposals (Chief of Staff): price per share, fees, cash amount.
    "  price_e4 INTEGER,"
    "  fees_cents INTEGER NOT NULL DEFAULT 0,"
    "  cash_amount_cents INTEGER)",
    "CREATE INDEX brokerage_entries_account_date ON brokerage_entries(account_id, entry_date, id)",

    // Last quote per symbol: the cache behind the summary and the offline
    // fallback ("stale as of").
    "CREATE TABLE quotes ("
    "  symbol TEXT PRIMARY KEY,"
    "  price_e4 INTEGER NOT NULL CHECK (price_e4 > 0),"
    "  quote_time INTEGER NOT NULL,"   // provider's market timestamp
    "  fetched_at INTEGER NOT NULL,"  // when zledger stored it
    "  source TEXT NOT NULL)",

    // Daily closes, like EquityTracker's price_history (unique symbol + date).
    // Only valid closes (> 0) are ever stored.
    "CREATE TABLE price_history ("
    "  symbol TEXT NOT NULL,"
    "  price_date TEXT NOT NULL,"
    "  close_e4 INTEGER NOT NULL CHECK (close_e4 > 0),"
    "  PRIMARY KEY (symbol, price_date)) WITHOUT ROWID",

    // Gap windows the provider had no data for (market holidays, etc.), so
    // backfill does not re-request them on every refresh.
    "CREATE TABLE price_gap_checks ("
    "  symbol TEXT NOT NULL,"
    "  gap_start TEXT NOT NULL,"
    "  gap_end TEXT NOT NULL,"
    "  checked_at INTEGER NOT NULL,"
    "  PRIMARY KEY (symbol, gap_start, gap_end)) WITHOUT ROWID",

    "CREATE TABLE settings ("
    "  key TEXT PRIMARY KEY,"
    "  value TEXT NOT NULL) WITHOUT ROWID",

    // Authentication (single user, decided by Stephen): exactly one row,
    // enforced by CHECK (id = 1). No default credentials: the row is created
    // only by the first-run setup wizard.
    "CREATE TABLE auth_user ("
    "  id INTEGER PRIMARY KEY CHECK (id = 1),"
    "  password_hash TEXT NOT NULL,"  // libsodium argon2id string (crypto_pwhash_str)
    "  totp_enabled INTEGER NOT NULL DEFAULT 0 CHECK (totp_enabled IN (0, 1)),"
    "  totp_secret BLOB,"            // raw secret; NULL when TOTP is off
    "  totp_last_step INTEGER NOT NULL DEFAULT 0," // replay guard
    "  created_at INTEGER NOT NULL DEFAULT (unixepoch()))",

    // Failed sign-in counter and lockout deadline, persisted across restarts.
    "CREATE TABLE auth_lockout ("
    "  id INTEGER PRIMARY KEY CHECK (id = 1),"
    "  failed_attempts INTEGER NOT NULL DEFAULT 0,"
    "  locked_until INTEGER NOT NULL DEFAULT 0,"
    "  last_failure_at INTEGER NOT NULL DEFAULT 0)",
    "INSERT INTO auth_lockout (id) VALUES (1)",
};

} // namespace

Database::Database()
    : m_connection(QStringLiteral("zledger-") + QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

Database::~Database() { close(); }

bool Database::open(const QString &path) {
  close();
  if (path != QLatin1String(":memory:")) {
    setError(QStringLiteral("A ledger on disk must be encrypted."));
    return false;
  }
  return openConnection() && migrate();
}

bool Database::openConnection() {
  m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connection);
  m_db.setDatabaseName(QStringLiteral(":memory:"));
  if (!m_db.open()) {
    setError(m_db.lastError().text());
    return false;
  }
  if (!exec(QStringLiteral("PRAGMA foreign_keys = ON")) ||
      !exec(QStringLiteral("PRAGMA temp_store = MEMORY")))
    return false;
  return true;
}

void Database::closeConnection() {
  m_autosave.reset();
  if (m_db.isValid()) {
    if (m_encrypted)
      wipeSqliteMemory();
    m_db.close();
    m_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(m_connection);
  }
}

void Database::close() {
  if (m_encrypted && !m_deferCreate && m_db.isOpen())
    save(false);
  closeConnection();
  wipeKey();
  m_encrypted = false;
  m_deferCreate = false;
  m_savedChanges = 0;
  m_lockFile.reset();
}

bool Database::isOpen() const { return m_db.isOpen(); }

bool Database::exec(const QString &sql) {
  QSqlQuery q(m_db);
  if (!q.exec(sql)) {
    setError(q.lastError().text());
    return false;
  }
  return true;
}

int Database::schemaVersion() {
  QSqlQuery q(m_db);
  if (!q.exec(QStringLiteral("PRAGMA user_version")) || !q.next())
    return -1;
  return q.value(0).toInt();
}

bool Database::migrate() {
  const int version = schemaVersion();
  if (version < 0) {
    setError(QStringLiteral("cannot read schema version"));
    return false;
  }
  if (version > kSchemaVersion) {
    setError(QStringLiteral("database schema version %1 is newer than this zledger supports (%2)")
                 .arg(version)
                 .arg(kSchemaVersion));
    return false;
  }
  if (version == kSchemaVersion)
    return true;

  // Schema 6 rebuilds the accounts table to allow the credit_card type. With
  // foreign keys on, dropping the old table would cascade-delete its entries,
  // and the pragma cannot change inside a transaction, so turn them off first.
  const bool rebuildAccounts = version < 6;
  if (rebuildAccounts && !exec(QStringLiteral("PRAGMA foreign_keys = OFF")))
    return false;
  const auto restoreForeignKeys = [this, rebuildAccounts] {
    if (rebuildAccounts)
      exec(QStringLiteral("PRAGMA foreign_keys = ON"));
  };

  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    restoreForeignKeys();
    return false;
  }
  if (version < 1) {
    for (const char *sql : kSchemaV1) {
      if (!exec(QString::fromLatin1(sql))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
  }
  if (version < 2) {
    auto rollback = [this, &restoreForeignKeys](const QString &error) {
      m_db.rollback();
      restoreForeignKeys();
      setError(error);
      return false;
    };
    bool hasColumn = false;
    {
      QSqlQuery info(m_db);
      if (!info.exec(QStringLiteral("PRAGMA table_info(accounts)"))) {
        const QString error = info.lastError().text();
        info.finish();
        return rollback(error);
      }
      while (info.next())
        if (info.value(1).toString() == QLatin1String("opening_date"))
          hasColumn = true;
    }
    if (!hasColumn && !exec(QStringLiteral("ALTER TABLE accounts ADD COLUMN opening_date TEXT"))) {
      m_db.rollback();
      restoreForeignKeys();
      return false;
    }

    struct Opening {
      qint64 id;
      QDate date;
    };
    QVector<Opening> openings;
    {
      QSqlQuery q(m_db);
      if (!q.exec(QStringLiteral(
              "SELECT a.id, a.created_at, a.opening_date, "
              " (SELECT MIN(d) FROM ("
              "   SELECT entry_date AS d FROM bank_entries WHERE account_id = a.id "
              "   UNION ALL "
              "   SELECT entry_date AS d FROM brokerage_entries WHERE account_id = a.id)) "
              "FROM accounts a"))) {
        const QString error = q.lastError().text();
        q.finish();
        return rollback(error);
      }
      while (q.next()) {
        if (QDate::fromString(q.value(2).toString(), Qt::ISODate).isValid())
          continue; // A repeated migration keeps dates already assigned.
        QDate opening = QDateTime::fromSecsSinceEpoch(q.value(1).toLongLong()).toLocalTime().date();
        const QDate earliest = QDate::fromString(q.value(3).toString(), Qt::ISODate);
        if (earliest.isValid() && (!opening.isValid() || earliest < opening))
          opening = earliest;
        openings.append({q.value(0).toLongLong(), opening});
      }
    }
    for (const auto &o : openings) {
      QSqlQuery u(m_db);
      u.prepare(QStringLiteral("UPDATE accounts SET opening_date = ? WHERE id = ?"));
      u.addBindValue(o.date.toString(Qt::ISODate));
      u.addBindValue(o.id);
      if (!u.exec()) {
        const QString error = u.lastError().text();
        u.finish();
        return rollback(error);
      }
    }
  }
  if (version < 3) {
    // Schema 3: cleared and reconciled already exist as separate flags.
    // Add the per-account reconcile history.
    const char *const kSchemaV3[] = {
        "CREATE TABLE IF NOT EXISTS reconcile_history ("
        "  id INTEGER PRIMARY KEY,"
        "  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,"
        "  statement_date TEXT NOT NULL,"
        "  ending_balance_cents INTEGER NOT NULL,"
        "  finished_at INTEGER NOT NULL DEFAULT (unixepoch()))",
        "CREATE INDEX IF NOT EXISTS reconcile_history_account"
        "  ON reconcile_history(account_id, statement_date, id)",
    };
    for (const char *sql : kSchemaV3) {
      if (!exec(QString::fromLatin1(sql))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
  }
  if (version < 4) {
    // Schema 4: holdings become rows of their own, keyed by id, so a holding
    // can have no ticker and can be priced by hand.
    const char *const kSchemaV4[] = {
        "CREATE TABLE IF NOT EXISTS securities ("
        "  id INTEGER PRIMARY KEY,"
        "  ticker TEXT,"
        "  name TEXT NOT NULL DEFAULT '',"
        "  price_mode TEXT NOT NULL DEFAULT 'auto' CHECK (price_mode IN ('auto', 'manual')),"
        "  manual_price_e4 INTEGER CHECK (manual_price_e4 IS NULL OR manual_price_e4 > 0),"
        "  manual_price_as_of TEXT)",
        "CREATE UNIQUE INDEX IF NOT EXISTS securities_ticker ON securities(ticker) WHERE ticker IS NOT NULL",
    };
    for (const char *sql : kSchemaV4) {
      if (!exec(QString::fromLatin1(sql))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
    bool hasColumn = false;
    {
      QSqlQuery info(m_db);
      if (!info.exec(QStringLiteral("PRAGMA table_info(brokerage_entries)"))) {
        setError(info.lastError().text());
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
      while (info.next())
        if (info.value(1).toString() == QLatin1String("security_id"))
          hasColumn = true;
    }
    if (!hasColumn &&
        !exec(QStringLiteral("ALTER TABLE brokerage_entries ADD COLUMN security_id INTEGER REFERENCES securities(id)"))) {
      m_db.rollback();
      restoreForeignKeys();
      return false;
    }
    // One automatic holding per distinct symbol already used. Existing
    // holdings keep their symbol as both ticker and name.
    if (!exec(QStringLiteral(
            "INSERT OR IGNORE INTO securities (ticker, name, price_mode) "
            "SELECT DISTINCT symbol, symbol, 'auto' FROM brokerage_entries WHERE symbol <> '' ORDER BY symbol")) ||
        !exec(QStringLiteral(
            "UPDATE brokerage_entries SET security_id = "
            "(SELECT s.id FROM securities s WHERE s.ticker = brokerage_entries.symbol) "
            "WHERE symbol <> '' AND security_id IS NULL")) ||
        !exec(QStringLiteral("CREATE INDEX IF NOT EXISTS brokerage_entries_security ON brokerage_entries(security_id)"))) {
      m_db.rollback();
      restoreForeignKeys();
      return false;
    }
  }
  if (version < 5) {
    // Schema 5: append-only entry edit history. No foreign keys, so history
    // outlives the entries and accounts it describes.
    const char *const kSchemaV5[] = {
        "CREATE TABLE IF NOT EXISTS entry_history ("
        "  id INTEGER PRIMARY KEY,"
        "  entry_id INTEGER NOT NULL,"
        "  account_id INTEGER NOT NULL,"
        "  account_name TEXT NOT NULL DEFAULT '',"
        "  entry_kind TEXT NOT NULL CHECK (entry_kind IN ('bank', 'brokerage')),"
        "  change_type TEXT NOT NULL CHECK (change_type IN ('edit', 'delete')),"
        "  changed_at TEXT NOT NULL,"
        "  snapshot TEXT NOT NULL)",
        "CREATE INDEX IF NOT EXISTS entry_history_entry ON entry_history(entry_kind, entry_id, id)",
        "CREATE INDEX IF NOT EXISTS entry_history_account ON entry_history(account_id, change_type, id)",
        "CREATE TRIGGER IF NOT EXISTS entry_history_no_update BEFORE UPDATE ON entry_history"
        "  BEGIN SELECT RAISE(ABORT, 'entry history is append-only'); END",
        "CREATE TRIGGER IF NOT EXISTS entry_history_no_delete BEFORE DELETE ON entry_history"
        "  BEGIN SELECT RAISE(ABORT, 'entry history is append-only'); END",
    };
    for (const char *sql : kSchemaV5) {
      if (!exec(QString::fromLatin1(sql))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
  }
  if (version < 6) {
    // Schema 6: accounts may be credit cards. SQLite cannot change a CHECK
    // constraint, so rebuild the accounts table with the wider list. Rows,
    // ids and sort order are copied unchanged; existing accounts stay as
    // they are.
    const char *const kSchemaV6[] = {
        "CREATE TABLE accounts_v6 ("
        "  id INTEGER PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  type TEXT NOT NULL CHECK (type IN ('bank', 'brokerage', 'credit_card')),"
        "  starting_balance_cents INTEGER NOT NULL DEFAULT 0,"
        "  sort_order INTEGER NOT NULL DEFAULT 0,"
        "  created_at INTEGER NOT NULL DEFAULT (unixepoch()),"
        "  opening_date TEXT)",
        "INSERT INTO accounts_v6 (id, name, type, starting_balance_cents, sort_order, created_at, opening_date) SELECT id, name, type, starting_balance_cents, sort_order, created_at, opening_date FROM accounts",
        "DROP TABLE accounts",
        "ALTER TABLE accounts_v6 RENAME TO accounts",
    };
    for (const char *sql : kSchemaV6) {
      if (!exec(QString::fromLatin1(sql))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
    {
      QSqlQuery check(m_db);
      const bool ok = check.exec(QStringLiteral("PRAGMA foreign_key_check"));
      const bool broken = ok && check.next();
      check.finish();
      if (!ok || broken) {
        m_db.rollback();
        restoreForeignKeys();
        setError(QStringLiteral("foreign key check failed after the schema 6 migration"));
        return false;
      }
    }
  }
  if (version < 7) {
    // Schema 7: optimistic concurrency for the shared server. Every mutable
    // row gets a version that starts at 1 and goes up by one on each update
    // (triggers below), and entry history records which device made a change
    // (NULL for changes made before schema 7 or by a local app). Columns are
    // added only when missing.
    auto rollback7 = [this, &restoreForeignKeys](const QString &error) {
      m_db.rollback();
      restoreForeignKeys();
      setError(error);
      return false;
    };
    auto hasColumn = [this](const QString &table, const QString &column, bool *found, QString *error) {
      QSqlQuery info(m_db);
      if (!info.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table))) {
        *error = info.lastError().text();
        return false;
      }
      *found = false;
      while (info.next())
        if (info.value(1).toString() == column)
          *found = true;
      return true;
    };
    for (const char *table : {"accounts", "bank_entries", "brokerage_entries", "transfers", "securities"}) {
      const QString t = QString::fromLatin1(table);
      bool found = false;
      QString error;
      if (!hasColumn(t, QStringLiteral("version"), &found, &error)) {
        rollback7(error);
        return false;
      }
      if (!found && !exec(QStringLiteral("ALTER TABLE %1 ADD COLUMN version INTEGER NOT NULL DEFAULT 1").arg(t))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
      if (!exec(QStringLiteral("CREATE TRIGGER IF NOT EXISTS %1_bump_version AFTER UPDATE ON %1 "
                               "WHEN NEW.version = OLD.version "
                               "BEGIN UPDATE %1 SET version = OLD.version + 1 WHERE id = NEW.id; END")
                    .arg(t))) {
        m_db.rollback();
        restoreForeignKeys();
        return false;
      }
    }
    bool found = false;
    QString error;
    if (!hasColumn(QStringLiteral("entry_history"), QStringLiteral("device"), &found, &error)) {
      rollback7(error);
      return false;
    }
    if (!found && !exec(QStringLiteral("ALTER TABLE entry_history ADD COLUMN device TEXT"))) {
      m_db.rollback();
      restoreForeignKeys();
      return false;
    }
  }
  if (!exec(QStringLiteral("PRAGMA user_version = %1").arg(kSchemaVersion)) || !m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    restoreForeignKeys();
    return false;
  }
  restoreForeignKeys();
  return true;
}

QString Database::defaultPath() {
  const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  QDir().mkpath(dir);
  return dir + QStringLiteral("/zledger.sqlite");
}

QVector<Account> Database::accounts() {
  QVector<Account> out;
  QSqlQuery q(m_db);
  if (!q.exec(QStringLiteral("SELECT id, name, type, starting_balance_cents, sort_order, opening_date "
                             "FROM accounts ORDER BY sort_order, id"))) {
    setError(q.lastError().text());
    return out;
  }
  while (q.next())
    out.append(readAccount(q));
  return out;
}

std::optional<Account> Database::account(qint64 id) {
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT id, name, type, starting_balance_cents, sort_order, opening_date "
                           "FROM accounts WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec() || !q.next())
    return std::nullopt;
  return readAccount(q);
}

std::optional<qint64> Database::addAccount(const Account &a) {
  if (m_writer) {
    auto r = m_writer->addAccount(a);
    if (!r) setError(m_writer->lastError());
    return r;
  }

  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("INSERT INTO accounts (name, type, starting_balance_cents, sort_order, opening_date) "
                           "VALUES (?, ?, ?, ?, ?)"));
  q.addBindValue(QVariant(a.name.isNull() ? QStringLiteral("") : a.name));
  q.addBindValue(accountTypeName(a.type));
  q.addBindValue(a.startingBalance);
  int order = a.sortOrder;
  if (order == 0) {
    QSqlQuery m(m_db);
    if (m.exec(QStringLiteral("SELECT COUNT(*), MAX(sort_order) FROM accounts")) && m.next() && m.value(0).toInt() > 0)
      order = m.value(1).toInt() + 1;
  }
  q.addBindValue(order);
  q.addBindValue((a.openingDate.isValid() ? a.openingDate : QDate::currentDate()).toString(Qt::ISODate));
  if (!q.exec()) {
    setError(q.lastError().text());
    return std::nullopt;
  }
  const qint64 id = q.lastInsertId().toLongLong();
  q.finish();
  persistChange();
  return id;
}

bool Database::moveAccount(qint64 id, int direction) {
  if (m_writer) {
    const bool ok = m_writer->moveAccount(id, direction);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  if (direction != -1 && direction != 1)
    return false;
  QVector<Account> list = accounts();
  int from = -1;
  for (int i = 0; i < list.size(); ++i)
    if (list.at(i).id == id)
      from = i;
  const int to = from + direction;
  if (from < 0 || to < 0 || to >= list.size())
    return false;
  list.swapItemsAt(from, to);
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE accounts SET sort_order = ? WHERE id = ?"));
    for (int i = 0; i < list.size(); ++i) {
      q.bindValue(0, i);
      q.bindValue(1, list.at(i).id);
      if (!q.exec()) {
        setError(q.lastError().text());
        q.finish();
        m_db.rollback();
        return false;
      }
    }
  }
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}

QVector<BankEntry> Database::bankEntries(qint64 accountId) {
  QVector<BankEntry> out;
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "SELECT id, account_id, entry_date, type, number, description, amount_cents, cleared, "
      "reconciled, notes, category, transfer_id FROM bank_entries "
      "WHERE account_id = ? ORDER BY entry_date, id"));
  q.addBindValue(accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return out;
  }
  while (q.next()) {
    BankEntry e;
    e.id = q.value(0).toLongLong();
    e.accountId = q.value(1).toLongLong();
    e.date = readDate(q.value(2));
    e.type = q.value(3).toString();
    e.number = q.value(4).toString();
    e.description = q.value(5).toString();
    e.amount = q.value(6).toLongLong();
    e.cleared = q.value(7).toInt() != 0;
    e.reconciled = q.value(8).toInt() != 0;
    e.notes = q.value(9).toString();
    e.category = q.value(10).toString();
    if (!q.value(11).isNull())
      e.transferId = q.value(11).toLongLong();
    out.append(e);
  }
  return out;
}

std::optional<qint64> Database::addBankEntry(const BankEntry &e) {
  if (m_writer) {
    auto r = m_writer->addBankEntry(e);
    if (!r) setError(m_writer->lastError());
    return r;
  }

  QString transferError;
  if (!ensureTransfer(m_db, e.transferId, &transferError)) {
    setError(transferError);
    return std::nullopt;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "INSERT INTO bank_entries (account_id, entry_date, type, number, description, amount_cents, "
      "cleared, reconciled, notes, category, transfer_id) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
  q.addBindValue(e.accountId);
  q.addBindValue(e.date.toString(Qt::ISODate));
  q.addBindValue(QVariant(e.type.isNull() ? QStringLiteral("") : e.type));
  q.addBindValue(QVariant(e.number.isNull() ? QStringLiteral("") : e.number));
  q.addBindValue(QVariant(e.description.isNull() ? QStringLiteral("") : e.description));
  q.addBindValue(e.amount);
  q.addBindValue(e.cleared ? 1 : 0);
  q.addBindValue(e.reconciled ? 1 : 0);
  q.addBindValue(QVariant(e.notes.isNull() ? QStringLiteral("") : e.notes));
  q.addBindValue(QVariant(e.category.isNull() ? QStringLiteral("") : e.category));
  q.addBindValue(e.transferId ? QVariant(*e.transferId) : QVariant(QMetaType(QMetaType::LongLong)));
  if (!q.exec()) {
    setError(q.lastError().text());
    return std::nullopt;
  }
  const qint64 id = q.lastInsertId().toLongLong();
  q.finish();
  persistChange();
  return id;
}

QVector<BrokerageEntry> Database::brokerageEntries(qint64 accountId) {
  QVector<BrokerageEntry> out;
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "SELECT b.id, b.account_id, b.entry_date, b.type, b.description, b.symbol, b.shares_e6, b.cost_basis_cents, "
      "b.notes, b.price_e4, b.fees_cents, b.cash_amount_cents, b.security_id, s.name, s.price_mode, "
      "s.manual_price_e4, s.manual_price_as_of, s.ticker FROM brokerage_entries b "
      "LEFT JOIN securities s ON s.id = b.security_id "
      "WHERE b.account_id = ? ORDER BY b.entry_date, b.id"));
  q.addBindValue(accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return out;
  }
  while (q.next()) {
    BrokerageEntry e;
    e.id = q.value(0).toLongLong();
    e.accountId = q.value(1).toLongLong();
    e.date = readDate(q.value(2));
    e.type = q.value(3).toString();
    e.description = q.value(4).toString();
    e.symbol = q.value(5).toString();
    e.shares = q.value(6).toLongLong();
    e.costBasis = q.value(7).toLongLong();
    e.notes = q.value(8).toString();
    if (!q.value(9).isNull())
      e.pricePerShare = q.value(9).toLongLong();
    e.fees = q.value(10).toLongLong();
    if (!q.value(11).isNull())
      e.cashAmount = q.value(11).toLongLong();
    e.securityId = q.value(12).toLongLong();
    e.holdingName = q.value(13).toString();
    if (e.securityId > 0) {
      const QString ticker = q.value(17).toString();
      e.holdingManual = q.value(14).toString() == QLatin1String("manual") || ticker.isEmpty();
      if (!q.value(15).isNull() && q.value(15).toLongLong() > 0)
        e.holdingManualPrice = q.value(15).toLongLong();
      e.holdingManualPriceAsOf = QDate::fromString(q.value(16).toString(), Qt::ISODate);
    }
    out.append(e);
  }
  return out;
}

// Finds or creates the holding for an entry. An explicit securityId wins
// (name-only holdings are chosen by id). Otherwise a ticker maps to its
// holding, created as automatic if new. Otherwise a name maps to the
// name-only holding with that name, created as manual if new.
std::optional<qint64> Database::resolveSecurity(const BrokerageEntry &e) {
  if (e.securityId > 0) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT id FROM securities WHERE id = ?"));
    q.addBindValue(e.securityId);
    if (q.exec() && q.next())
      return e.securityId;
    setError(QStringLiteral("The holding no longer exists."));
    return std::nullopt;
  }
  const QString ticker = e.symbol.trimmed().toUpper();
  const QString name = e.holdingName.trimmed();
  if (ticker.isEmpty() && name.isEmpty())
    return 0;
  QSqlQuery q(m_db);
  if (!ticker.isEmpty()) {
    q.prepare(QStringLiteral("SELECT id FROM securities WHERE ticker = ?"));
    q.addBindValue(ticker);
  } else {
    q.prepare(QStringLiteral("SELECT id FROM securities WHERE ticker IS NULL AND name = ? ORDER BY id LIMIT 1"));
    q.addBindValue(name);
  }
  if (!q.exec()) {
    setError(q.lastError().text());
    return std::nullopt;
  }
  if (q.next())
    return q.value(0).toLongLong();
  q.finish();
  QSqlQuery ins(m_db);
  ins.prepare(QStringLiteral("INSERT INTO securities (ticker, name, price_mode) VALUES (?, ?, ?)"));
  if (!ticker.isEmpty()) {
    ins.addBindValue(ticker);
    ins.addBindValue(name.isEmpty() ? ticker : name);
    ins.addBindValue(QStringLiteral("auto"));
  } else {
    ins.addBindValue(QVariant(QMetaType(QMetaType::QString)));
    ins.addBindValue(name);
    ins.addBindValue(QStringLiteral("manual"));
  }
  if (!ins.exec()) {
    setError(ins.lastError().text());
    return std::nullopt;
  }
  return ins.lastInsertId().toLongLong();
}

std::optional<qint64> Database::addBrokerageEntry(const BrokerageEntry &e) {
  if (m_writer) {
    auto r = m_writer->addBrokerageEntry(e);
    if (!r) setError(m_writer->lastError());
    return r;
  }

  const auto securityId = resolveSecurity(e);
  if (!securityId)
    return std::nullopt;
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "INSERT INTO brokerage_entries (account_id, entry_date, type, description, symbol, shares_e6, "
      "cost_basis_cents, notes, price_e4, fees_cents, cash_amount_cents, security_id) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
  q.addBindValue(e.accountId);
  q.addBindValue(e.date.toString(Qt::ISODate));
  q.addBindValue(QVariant(e.type.isNull() ? QStringLiteral("") : e.type));
  q.addBindValue(QVariant(e.description.isNull() ? QStringLiteral("") : e.description));
  q.addBindValue(QVariant(e.symbol.isNull() ? QStringLiteral("") : e.symbol));
  q.addBindValue(e.shares);
  q.addBindValue(e.costBasis);
  q.addBindValue(QVariant(e.notes.isNull() ? QStringLiteral("") : e.notes));
  q.addBindValue(e.pricePerShare ? QVariant(*e.pricePerShare) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(e.fees);
  q.addBindValue(e.cashAmount ? QVariant(*e.cashAmount) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(*securityId > 0 ? QVariant(*securityId) : QVariant(QMetaType(QMetaType::LongLong)));
  if (!q.exec()) {
    setError(q.lastError().text());
    return std::nullopt;
  }
  const qint64 id = q.lastInsertId().toLongLong();
  q.finish();
  persistChange();
  return id;
}


namespace {

QString textOrEmpty(const QString &s) { return s.isNull() ? QStringLiteral("") : s; }

bool ensureTransfer(QSqlDatabase &db, const std::optional<qint64> &id, QString *error) {
  if (!id)
    return true;
  QSqlQuery q(db);
  q.prepare(QStringLiteral("INSERT OR IGNORE INTO transfers (id) VALUES (?)"));
  q.addBindValue(*id);
  if (!q.exec()) {
    if (error)
      *error = q.lastError().text();
    return false;
  }
  return true;
}

} // namespace

bool Database::updateAccount(const Account &a) {
  if (m_writer) {
    const bool ok = m_writer->updateAccount(a);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  const auto existing = account(a.id);
  if (!existing) {
    setError(QStringLiteral("The account no longer exists."));
    return false;
  }
  if (existing->type != a.type && entryCount(a.id) > 0) {
    setError(QStringLiteral("The account type cannot change while the account has entries."));
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("UPDATE accounts SET name = ?, type = ?, starting_balance_cents = ?, "
                         "opening_date = COALESCE(?, opening_date) WHERE id = ?"));
  q.addBindValue(textOrEmpty(a.name));
  q.addBindValue(accountTypeName(a.type));
  q.addBindValue(a.startingBalance);
  const QDate opening = a.openingDate.isValid() ? a.openingDate : existing->openingDate;
  q.addBindValue(opening.toString(Qt::ISODate));
  q.addBindValue(a.id);
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  q.finish();
  persistChange();
  return true;
}

int Database::entryCount(qint64 accountId) {
  int count = 0;
  for (const char *table : {"bank_entries", "brokerage_entries"}) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM %1 WHERE account_id = ?").arg(QLatin1String(table)));
    q.addBindValue(accountId);
    if (q.exec() && q.next())
      count += q.value(0).toInt();
  }
  return count;
}

bool Database::deleteAccount(qint64 id) {
  if (m_writer) {
    const bool ok = m_writer->deleteAccount(id);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  if (!account(id)) {
    setError(QStringLiteral("The account no longer exists."));
    return false;
  }
  const int n = entryCount(id);
  if (n > 0) {
    setError(n == 1 ? QStringLiteral("This account has 1 entry. Delete its entries before deleting the account.")
                    : QStringLiteral("This account has %1 entries. Delete its entries before deleting the account.").arg(n));
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("DELETE FROM accounts WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  q.finish();
  persistChange();
  return true;
}

bool Database::updateBankEntry(const BankEntry &e) {
  if (m_writer) {
    const bool ok = m_writer->updateBankEntry(e);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  const auto prior = bankEntry(e.id);
  if (!prior || prior->accountId != e.accountId) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  QString error;
  if (!ensureTransfer(m_db, e.transferId, &error)) {
    setError(error);
    m_db.rollback();
    return false;
  }
  if (!sameBankContent(*prior, e) &&
      !recordEntryHistory(EntryKind::Bank, e.id, e.accountId, QStringLiteral("edit"), bankSnapshot(*prior))) {
    m_db.rollback();
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "UPDATE bank_entries SET entry_date = ?, type = ?, number = ?, description = ?, amount_cents = ?, "
      "cleared = ?, reconciled = ?, notes = ?, category = ?, transfer_id = ? WHERE id = ? AND account_id = ?"));
  q.addBindValue(e.date.toString(Qt::ISODate));
  q.addBindValue(textOrEmpty(e.type));
  q.addBindValue(textOrEmpty(e.number));
  q.addBindValue(textOrEmpty(e.description));
  q.addBindValue(e.amount);
  q.addBindValue(e.cleared ? 1 : 0);
  q.addBindValue(e.reconciled ? 1 : 0);
  q.addBindValue(textOrEmpty(e.notes));
  q.addBindValue(textOrEmpty(e.category));
  q.addBindValue(e.transferId ? QVariant(*e.transferId) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(e.id);
  q.addBindValue(e.accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    m_db.rollback();
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    m_db.rollback();
    return false;
  }
  q.finish();
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}

bool Database::deleteBankEntry(qint64 id) {
  if (m_writer) {
    const bool ok = m_writer->deleteBankEntry(id);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  const auto prior = bankEntry(id);
  if (!prior) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  if (!recordEntryHistory(EntryKind::Bank, id, prior->accountId, QStringLiteral("delete"), bankSnapshot(*prior))) {
    m_db.rollback();
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("DELETE FROM bank_entries WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    m_db.rollback();
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    m_db.rollback();
    return false;
  }
  q.finish();
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}

bool Database::setBankEntryFlags(qint64 id, bool cleared, bool reconciled) {
  if (m_writer) {
    const bool ok = m_writer->setBankEntryFlags(id, cleared, reconciled);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("UPDATE bank_entries SET cleared = ?, reconciled = ? WHERE id = ?"));
  q.addBindValue(cleared ? 1 : 0);
  q.addBindValue(reconciled ? 1 : 0);
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  q.finish();
  persistChange();
  return true;
}

bool Database::updateBrokerageEntry(const BrokerageEntry &e) {
  if (m_writer) {
    const bool ok = m_writer->updateBrokerageEntry(e);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  const auto prior = brokerageEntry(e.id);
  if (!prior || prior->accountId != e.accountId) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  const auto securityId = resolveSecurity(e);
  if (!securityId) {
    m_db.rollback();
    return false;
  }
  BrokerageEntry after = e;
  after.securityId = *securityId;
  if (!sameBrokerageContent(*prior, after) &&
      !recordEntryHistory(EntryKind::Brokerage, e.id, e.accountId, QStringLiteral("edit"),
                          brokerageSnapshot(*prior))) {
    m_db.rollback();
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "UPDATE brokerage_entries SET entry_date = ?, type = ?, description = ?, symbol = ?, shares_e6 = ?, "
      "cost_basis_cents = ?, notes = ?, price_e4 = ?, fees_cents = ?, cash_amount_cents = ?, security_id = ? "
      "WHERE id = ? AND account_id = ?"));
  q.addBindValue(e.date.toString(Qt::ISODate));
  q.addBindValue(textOrEmpty(e.type));
  q.addBindValue(textOrEmpty(e.description));
  q.addBindValue(textOrEmpty(e.symbol));
  q.addBindValue(e.shares);
  q.addBindValue(e.costBasis);
  q.addBindValue(textOrEmpty(e.notes));
  q.addBindValue(e.pricePerShare ? QVariant(*e.pricePerShare) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(e.fees);
  q.addBindValue(e.cashAmount ? QVariant(*e.cashAmount) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(*securityId > 0 ? QVariant(*securityId) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(e.id);
  q.addBindValue(e.accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    m_db.rollback();
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    m_db.rollback();
    return false;
  }
  q.finish();
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}

bool Database::deleteBrokerageEntry(qint64 id) {
  if (m_writer) {
    const bool ok = m_writer->deleteBrokerageEntry(id);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  const auto prior = brokerageEntry(id);
  if (!prior) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  if (!recordEntryHistory(EntryKind::Brokerage, id, prior->accountId, QStringLiteral("delete"), brokerageSnapshot(*prior))) {
    m_db.rollback();
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("DELETE FROM brokerage_entries WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    m_db.rollback();
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    m_db.rollback();
    return false;
  }
  q.finish();
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}

QString Database::setting(const QString &key, const QString &fallback) {
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
  q.addBindValue(key);
  if (q.exec() && q.next())
    return q.value(0).toString();
  return fallback;
}

bool Database::setSetting(const QString &key, const QString &value) {
  if (m_writer) {
    const bool ok = m_writer->setSetting(key, value);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  QSqlQuery q(m_db);
  q.prepare(QStringLiteral(
      "INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value"));
  q.addBindValue(key);
  q.addBindValue(value);
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  persistChange();
  return true;
}

bool Database::setBankEntryCleared(qint64 id, bool cleared) {
  if (m_writer) {
    const bool ok = m_writer->setBankEntryCleared(id, cleared);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("UPDATE bank_entries SET cleared = ? WHERE id = ?"));
  q.addBindValue(cleared ? 1 : 0);
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The entry no longer exists."));
    return false;
  }
  q.finish();
  persistChange();
  return true;
}

namespace {
ReconcileRecord readReconcile(const QSqlQuery &q) {
  ReconcileRecord r;
  r.id = q.value(0).toLongLong();
  r.accountId = q.value(1).toLongLong();
  r.statementDate = QDate::fromString(q.value(2).toString(), Qt::ISODate);
  r.endingBalance = q.value(3).toLongLong();
  r.finishedAt = QDateTime::fromSecsSinceEpoch(q.value(4).toLongLong(), QTimeZone::utc());
  return r;
}
} // namespace

QVector<ReconcileRecord> Database::reconcileHistory(qint64 accountId) {
  QVector<ReconcileRecord> out;
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT id, account_id, statement_date, ending_balance_cents, finished_at "
                           "FROM reconcile_history WHERE account_id = ? ORDER BY statement_date, id"));
  q.addBindValue(accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return out;
  }
  while (q.next())
    out.append(readReconcile(q));
  return out;
}

std::optional<ReconcileRecord> Database::lastReconcile(qint64 accountId) {
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT id, account_id, statement_date, ending_balance_cents, finished_at "
                           "FROM reconcile_history WHERE account_id = ? "
                           "ORDER BY statement_date DESC, id DESC LIMIT 1"));
  q.addBindValue(accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return std::nullopt;
  }
  if (!q.next())
    return std::nullopt;
  return readReconcile(q);
}

bool Database::finishReconcile(qint64 accountId, QDate statementDate, Cents endingBalance,
                               const QVector<qint64> &entryIds, QDateTime finishedAt) {
  if (m_writer) {
    const bool ok = m_writer->finishReconcile(accountId, statementDate, endingBalance, entryIds);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }
  if (!finishedAt.isValid())
    finishedAt = QDateTime::currentDateTimeUtc();
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  for (const qint64 id : entryIds) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE bank_entries SET reconciled = 1, cleared = 1 "
                             "WHERE id = ? AND account_id = ? AND reconciled = 0"));
    q.addBindValue(id);
    q.addBindValue(accountId);
    if (!q.exec() || q.numRowsAffected() != 1) {
      const QString error = q.lastError().text();
      q.finish();
      m_db.rollback();
      setError(error.isEmpty() ? QStringLiteral("An entry to reconcile is missing or already reconciled.") : error);
      return false;
    }
  }
  QSqlQuery h(m_db);
  h.prepare(QStringLiteral("INSERT INTO reconcile_history (account_id, statement_date, ending_balance_cents, finished_at) "
                           "VALUES (?, ?, ?, ?)"));
  h.addBindValue(accountId);
  h.addBindValue(statementDate.toString(Qt::ISODate));
  h.addBindValue(endingBalance);
  h.addBindValue(finishedAt.toUTC().toSecsSinceEpoch());
  if (!h.exec()) {
    const QString error = h.lastError().text();
    h.finish();
    m_db.rollback();
    setError(error);
    return false;
  }
  h.finish();
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    m_db.rollback();
    return false;
  }
  persistChange();
  return true;
}


namespace {
Security readSecurity(const QSqlQuery &q) {
  Security s;
  s.id = q.value(0).toLongLong();
  s.ticker = q.value(1).toString();
  s.name = q.value(2).toString();
  s.manualPrice = q.value(3).toString() == QLatin1String("manual") || s.ticker.isEmpty();
  if (!q.value(4).isNull() && q.value(4).toLongLong() > 0)
    s.manualPriceValue = q.value(4).toLongLong();
  s.manualPriceAsOf = QDate::fromString(q.value(5).toString(), Qt::ISODate);
  return s;
}

constexpr const char *kSecuritySelect =
    "SELECT id, ticker, name, price_mode, manual_price_e4, manual_price_as_of FROM securities ";
} // namespace

QVector<Security> Database::securities() {
  QVector<Security> out;
  QSqlQuery q(m_db);
  if (!q.exec(QString::fromLatin1(kSecuritySelect) + QStringLiteral("ORDER BY COALESCE(ticker, name), id"))) {
    setError(q.lastError().text());
    return out;
  }
  while (q.next())
    out.append(readSecurity(q));
  return out;
}

std::optional<Security> Database::security(qint64 id) {
  QSqlQuery q(m_db);
  q.prepare(QString::fromLatin1(kSecuritySelect) + QStringLiteral("WHERE id = ?"));
  q.addBindValue(id);
  if (q.exec() && q.next())
    return readSecurity(q);
  return std::nullopt;
}

std::optional<Security> Database::securityByTicker(const QString &ticker) {
  QSqlQuery q(m_db);
  q.prepare(QString::fromLatin1(kSecuritySelect) + QStringLiteral("WHERE ticker = ?"));
  q.addBindValue(ticker.trimmed().toUpper());
  if (q.exec() && q.next())
    return readSecurity(q);
  return std::nullopt;
}

bool Database::updateSecurity(const Security &in) {
  if (m_writer) {
    const bool ok = m_writer->updateSecurity(in);
    if (!ok) setError(m_writer->lastError());
    return ok;
  }

  Security s = in;
  s.ticker = s.ticker.trimmed().toUpper();
  s.name = s.name.trimmed();
  if (s.ticker.isEmpty() && s.name.isEmpty()) {
    setError(QStringLiteral("Enter a name for a holding without a ticker."));
    return false;
  }
  if (s.ticker.isEmpty())
    s.manualPrice = true;
  if (s.name.isEmpty())
    s.name = s.ticker;
  if (s.manualPriceValue && *s.manualPriceValue <= 0) {
    setError(QStringLiteral("Enter a manual price greater than zero."));
    return false;
  }
  if (!s.ticker.isEmpty()) {
    const auto other = securityByTicker(s.ticker);
    if (other && other->id != s.id) {
      setError(QStringLiteral("Another holding already uses the ticker %1.").arg(s.ticker));
      return false;
    }
  }
  if (!m_db.transaction()) {
    setError(m_db.lastError().text());
    return false;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("UPDATE securities SET ticker = ?, name = ?, price_mode = ?, manual_price_e4 = ?, "
                           "manual_price_as_of = ? WHERE id = ?"));
  q.addBindValue(s.ticker.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(s.ticker));
  q.addBindValue(s.name);
  q.addBindValue(s.manualPrice ? QStringLiteral("manual") : QStringLiteral("auto"));
  q.addBindValue(s.manualPriceValue ? QVariant(*s.manualPriceValue) : QVariant(QMetaType(QMetaType::LongLong)));
  q.addBindValue(s.manualPriceAsOf.isValid() ? QVariant(s.manualPriceAsOf.toString(Qt::ISODate))
                                            : QVariant(QMetaType(QMetaType::QString)));
  q.addBindValue(s.id);
  if (!q.exec()) {
    setError(q.lastError().text());
    m_db.rollback();
    return false;
  }
  if (q.numRowsAffected() == 0) {
    setError(QStringLiteral("The holding no longer exists."));
    m_db.rollback();
    return false;
  }
  // Keep the register's symbol column in step with the holding's ticker.
  QSqlQuery u(m_db);
  u.prepare(QStringLiteral("UPDATE brokerage_entries SET symbol = ? WHERE security_id = ?"));
  u.addBindValue(s.ticker.isEmpty() ? QStringLiteral("") : s.ticker);
  u.addBindValue(s.id);
  if (!u.exec()) {
    setError(u.lastError().text());
    m_db.rollback();
    return false;
  }
  if (!m_db.commit()) {
    setError(m_db.lastError().text());
    return false;
  }
  persistChange();
  return true;
}


// ---- Entry edit history (schema 5) ----

namespace {

QJsonObject bankSnapshot(const BankEntry &e) {
  QJsonObject o;
  o.insert(QStringLiteral("date"), e.date.toString(Qt::ISODate));
  o.insert(QStringLiteral("type"), e.type);
  o.insert(QStringLiteral("number"), e.number);
  o.insert(QStringLiteral("description"), e.description);
  o.insert(QStringLiteral("amount_cents"), e.amount);
  o.insert(QStringLiteral("cleared"), e.cleared);
  o.insert(QStringLiteral("reconciled"), e.reconciled);
  o.insert(QStringLiteral("notes"), e.notes);
  o.insert(QStringLiteral("category"), e.category);
  o.insert(QStringLiteral("transfer_id"), e.transferId ? QJsonValue(*e.transferId) : QJsonValue());
  return o;
}

QJsonObject brokerageSnapshot(const BrokerageEntry &e) {
  QJsonObject o;
  o.insert(QStringLiteral("date"), e.date.toString(Qt::ISODate));
  o.insert(QStringLiteral("type"), e.type);
  o.insert(QStringLiteral("description"), e.description);
  o.insert(QStringLiteral("symbol"), e.symbol);
  o.insert(QStringLiteral("holding_name"), e.holdingName);
  o.insert(QStringLiteral("security_id"), e.securityId);
  o.insert(QStringLiteral("shares_e6"), e.shares);
  o.insert(QStringLiteral("price_e4"), e.pricePerShare ? QJsonValue(*e.pricePerShare) : QJsonValue());
  o.insert(QStringLiteral("cost_basis_cents"), e.costBasis);
  o.insert(QStringLiteral("fees_cents"), e.fees);
  o.insert(QStringLiteral("cash_amount_cents"), e.cashAmount ? QJsonValue(*e.cashAmount) : QJsonValue());
  o.insert(QStringLiteral("notes"), e.notes);
  return o;
}

// Content compared to decide whether an edit changed anything. The cleared
// and reconciled flags are left out: ticks are not edits.
bool sameBankContent(const BankEntry &a, const BankEntry &b) {
  return a.date == b.date && a.type == b.type && a.number == b.number && a.description == b.description &&
         a.amount == b.amount && a.notes == b.notes && a.category == b.category && a.transferId == b.transferId;
}

bool sameBrokerageContent(const BrokerageEntry &a, const BrokerageEntry &b) {
  return a.date == b.date && a.type == b.type && a.description == b.description && a.symbol == b.symbol &&
         a.securityId == b.securityId && a.shares == b.shares && a.pricePerShare == b.pricePerShare &&
         a.costBasis == b.costBasis && a.fees == b.fees && a.cashAmount == b.cashAmount && a.notes == b.notes;
}

QString historyKindName(EntryKind k) {
  return k == EntryKind::Bank ? QStringLiteral("bank") : QStringLiteral("brokerage");
}

} // namespace

std::optional<BankEntry> Database::bankEntry(qint64 id) {
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT account_id FROM bank_entries WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec() || !q.next())
    return std::nullopt;
  const qint64 accountId = q.value(0).toLongLong();
  q.finish();
  for (const auto &e : bankEntries(accountId))
    if (e.id == id)
      return e;
  return std::nullopt;
}

std::optional<BrokerageEntry> Database::brokerageEntry(qint64 id) {
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT account_id FROM brokerage_entries WHERE id = ?"));
  q.addBindValue(id);
  if (!q.exec() || !q.next())
    return std::nullopt;
  const qint64 accountId = q.value(0).toLongLong();
  q.finish();
  for (const auto &e : brokerageEntries(accountId))
    if (e.id == id)
      return e;
  return std::nullopt;
}

bool Database::recordEntryHistory(EntryKind kind, qint64 entryId, qint64 accountId, const QString &changeType,
                                  const QJsonObject &snapshot) {
  QString accountName;
  QString accountType;
  {
    QSqlQuery a(m_db);
    a.prepare(QStringLiteral("SELECT name, type FROM accounts WHERE id = ?"));
    a.addBindValue(accountId);
    if (a.exec() && a.next()) {
      accountName = a.value(0).toString();
      accountType = a.value(1).toString();
    }
  }
  QJsonObject stored = snapshot;
  // Credit card entries share the bank_entries table, so their history rows
  // have entry_kind 'bank'. Record the account type so History and Deleted
  // Entries can show the card entry kind and the charge or payment side.
  if (kind == EntryKind::Bank && accountType == QLatin1String("credit_card"))
    stored.insert(QStringLiteral("account_type"), accountType);
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("INSERT INTO entry_history (entry_id, account_id, account_name, entry_kind, change_type, "
                           "changed_at, snapshot, device) VALUES (?, ?, ?, ?, ?, ?, ?, ?)"));
  q.addBindValue(entryId);
  q.addBindValue(accountId);
  q.addBindValue(accountName);
  q.addBindValue(historyKindName(kind));
  q.addBindValue(changeType);
  q.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
  q.addBindValue(QString::fromUtf8(QJsonDocument(stored).toJson(QJsonDocument::Compact)));
  q.addBindValue(m_historyDevice.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(m_historyDevice));
  if (!q.exec()) {
    setError(q.lastError().text());
    return false;
  }
  return true;
}

namespace {
QVector<EntryHistoryRecord> readHistory(QSqlQuery &q) {
  QVector<EntryHistoryRecord> out;
  while (q.next()) {
    EntryHistoryRecord r;
    r.id = q.value(0).toLongLong();
    r.entryId = q.value(1).toLongLong();
    r.accountId = q.value(2).toLongLong();
    r.accountName = q.value(3).toString();
    r.kind = q.value(4).toString() == QLatin1String("brokerage") ? EntryKind::Brokerage : EntryKind::Bank;
    r.deleted = q.value(5).toString() == QLatin1String("delete");
    r.changedAt = QDateTime::fromString(q.value(6).toString(), Qt::ISODate).toUTC();
    r.changedAt.setTimeZone(QTimeZone::utc());
    r.snapshot = QJsonDocument::fromJson(q.value(7).toString().toUtf8()).object();
    r.device = q.value(8).toString();
    out.append(r);
  }
  return out;
}

const QString kHistorySelect = QStringLiteral(
    "SELECT id, entry_id, account_id, account_name, entry_kind, change_type, changed_at, snapshot, device "
    "FROM entry_history ");
} // namespace

QVector<EntryHistoryRecord> Database::entryHistory(EntryKind kind, qint64 entryId) {
  QVector<EntryHistoryRecord> out;
  QSqlQuery q(m_db);
  q.prepare(kHistorySelect + QStringLiteral("WHERE entry_kind = ? AND entry_id = ? ORDER BY id"));
  q.addBindValue(historyKindName(kind));
  q.addBindValue(entryId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return out;
  }
  return readHistory(q);
}

QVector<EntryHistoryRecord> Database::deletedEntries(qint64 accountId) {
  QVector<EntryHistoryRecord> out;
  QSqlQuery q(m_db);
  q.prepare(kHistorySelect +
            QStringLiteral("WHERE account_id = ? AND change_type = 'delete' ORDER BY changed_at DESC, id DESC"));
  q.addBindValue(accountId);
  if (!q.exec()) {
    setError(q.lastError().text());
    return out;
  }
  return readHistory(q);
}

QVector<EntryHistoryRecord> Database::entryHistoryForLife(const EntryHistoryRecord &deleted) {
  // Rows for the same entry id and kind, after the previous delete of that id
  // (ids can be reused after the highest id is deleted) and up to this delete.
  QVector<EntryHistoryRecord> out;
  const auto all = entryHistory(deleted.kind, deleted.entryId);
  qint64 start = 0;
  for (const auto &r : all) {
    if (r.id >= deleted.id)
      break;
    if (r.deleted)
      start = r.id;
  }
  for (const auto &r : all)
    if (r.id > start && r.id <= deleted.id)
      out.append(r);
  return out;
}

QVector<EntryHistoryRecord> Database::liveEntryHistory(EntryKind kind, qint64 entryId) {
  QVector<EntryHistoryRecord> out;
  for (const auto &r : entryHistory(kind, entryId)) {
    if (r.deleted)
      out.clear(); // an earlier entry with this id was deleted
    else
      out.append(r);
  }
  return out;
}

qint64 Database::rowVersion(const QString &table, qint64 id) {
  static const QStringList allowed = {QStringLiteral("accounts"), QStringLiteral("bank_entries"),
                                      QStringLiteral("brokerage_entries"), QStringLiteral("transfers"),
                                      QStringLiteral("securities")};
  if (!allowed.contains(table)) {
    setError(QStringLiteral("Unknown table for row versions."));
    return -1;
  }
  QSqlQuery q(m_db);
  q.prepare(QStringLiteral("SELECT version FROM %1 WHERE id = ?").arg(table));
  q.addBindValue(id);
  if (!q.exec()) {
    setError(q.lastError().text());
    return -1;
  }
  if (!q.next())
    return 0;
  return q.value(0).toLongLong();
}

} // namespace zledger

