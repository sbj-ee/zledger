#include "Auth.hpp"
#include "Database.hpp"
#include "FakeQuoteProvider.hpp"
#include "QuoteService.hpp"
#include "Reconcile.hpp"
#include "Valuation.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
// Synthetic test data only.
const QString kPassword = QStringLiteral("synthetic test password");
const QDate kOpening(2026, 12, 31);

QByteArray readAll(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void create(Database &db, const QString &path) {
  db.attachEncryptedPath(path);
  AuthManager auth(db);
  QVERIFY(auth.setUp(kPassword));
  QCOMPARE(auth.signIn(kPassword, QString(), 1000), SignInResult::Ok);
}

qint64 add(Database &db, qint64 account, int day, const char *type, Cents amount,
           std::optional<qint64> transfer = std::nullopt) {
  BankEntry e;
  e.accountId = account;
  e.date = QDate(2027, 1, day);
  e.type = QString::fromLatin1(type);
  e.description = QStringLiteral("Example ") + e.type;
  e.amount = amount;
  e.transferId = transfer;
  return db.addBankEntry(e).value_or(0);
}

bool sql(Database &db, const QString &text) {
  QSqlQuery q(db.db());
  return q.exec(text);
}

QVariant scalar(Database &db, const QString &text) {
  QSqlQuery q(db.db());
  if (!q.exec(text) || !q.next())
    return {};
  return q.value(0);
}

// Turns a current ledger into a schema 5 ledger: the accounts table of 0.8.0
// allows only bank and brokerage accounts.
bool makeSchema5(Database &db) {
  const QStringList steps = {
      QStringLiteral("PRAGMA foreign_keys = OFF"),
      QStringLiteral("BEGIN"),
      QStringLiteral("CREATE TABLE accounts_v5 (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                     "type TEXT NOT NULL CHECK (type IN ('bank', 'brokerage')), "
                     "starting_balance_cents INTEGER NOT NULL DEFAULT 0, "
                     "sort_order INTEGER NOT NULL DEFAULT 0, "
                     "created_at INTEGER NOT NULL DEFAULT (unixepoch()), opening_date TEXT)"),
      QStringLiteral("INSERT INTO accounts_v5 SELECT id, name, type, starting_balance_cents, sort_order, "
                     "created_at, opening_date FROM accounts"),
      QStringLiteral("DROP TABLE accounts"),
      QStringLiteral("ALTER TABLE accounts_v5 RENAME TO accounts"),
      QStringLiteral("PRAGMA user_version = 5"),
      QStringLiteral("COMMIT"),
      QStringLiteral("PRAGMA foreign_keys = ON"),
  };
  for (const QString &step : steps)
    if (!sql(db, step))
      return false;
  return db.save(true);
}
} // namespace

class TstCreditCard : public QObject {
  Q_OBJECT
private slots:
  void balanceAndNetWorth() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 250001, 0, kOpening});
    const qint64 brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 50000, 0, kOpening});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    Valuator val(db, quotes);
    Summary s = val.summary();
    QVERIFY(!s.hasCreditCards);
    QCOMPARE(s.total, 300001);

    const qint64 card = *db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 123456, 0, kOpening});
    QCOMPARE(db.account(card)->type, AccountType::CreditCard);
    QCOMPARE(db.account(card)->startingBalance, 123456);
    QCOMPARE(scalar(db, QStringLiteral("SELECT type FROM accounts WHERE id = %1").arg(card)).toString(),
             QStringLiteral("credit_card"));

    QVERIFY(add(db, card, 2, "charge", 10001));
    QVERIFY(add(db, card, 3, "payment", -20000));
    QVERIFY(add(db, card, 4, "refund", -2550));
    QVERIFY(add(db, card, 5, "fee", 1299));
    BankEntry early;
    early.accountId = card;
    early.date = kOpening.addDays(-1);
    early.type = QStringLiteral("charge");
    early.amount = 99999;
    QVERIFY(db.addBankEntry(early));

    const auto entries = db.bankEntries(card);
    QCOMPARE(runningBalances(*db.account(card), entries),
             (QVector<Cents>{123456, 133457, 113457, 110907, 112206}));
    QCOMPARE(bankBalance(*db.account(card), entries), 112206);
    QCOMPARE(scalar(db, QStringLiteral("SELECT COUNT(*) FROM bank_entries WHERE typeof(amount_cents) <> 'integer'")).toInt(), 0);

    const qint64 second = *db.addAccount({0, QStringLiteral("Example Overpaid Card"), AccountType::CreditCard, 0, 0, kOpening});
    QVERIFY(add(db, second, 2, "refund", -100));

    s = val.summary();
    QVERIFY(s.hasCreditCards);
    QCOMPARE(val.valueAccount(*db.account(card), QDateTime::currentDateTimeUtc()).value, 112206);
    QCOMPARE(s.assets, 300001);
    QCOMPARE(s.liabilities, 112206 - 100);
    QCOMPARE(s.total, 300001 - 112206 + 100);
    QCOMPARE(val.valueAccount(*db.account(bank), QDateTime::currentDateTimeUtc()).value, 250001);
    QCOMPARE(val.valueAccount(*db.account(brok), QDateTime::currentDateTimeUtc()).value, 50000);

    QCOMPARE(formatOwed(123456), QStringLiteral("Owed $1,234.56"));
    QCOMPARE(formatOwed(-100), QStringLiteral("Credit $1.00"));
    QCOMPARE(formatOwed(0), QStringLiteral("$0.00"));
  }

  void paymentFromCheckingIsLinkedTransfer() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 100000, 0, kOpening});
    const qint64 card = *db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 40000, 0, kOpening});
    FakeQuoteProvider fake;
    QuoteService quotes(db, fake);
    Valuator val(db, quotes);
    const Cents before = val.summary().total;

    const qint64 out = add(db, bank, 3, "transfer", -15025, qint64(7));
    const qint64 in = add(db, card, 3, "payment", -15025, qint64(7));
    QVERIFY(out && in);
    QCOMPARE(db.bankEntry(out)->transferId, std::optional<qint64>(7));
    QCOMPARE(db.bankEntry(in)->transferId, std::optional<qint64>(7));
    QCOMPARE(scalar(db, QStringLiteral("SELECT COUNT(*) FROM transfers WHERE id = 7")).toInt(), 1);
    QCOMPARE(bankBalance(*db.account(bank), db.bankEntries(bank)), 100000 - 15025);
    QCOMPARE(bankBalance(*db.account(card), db.bankEntries(card)), 40000 - 15025);
    // Paying a card moves money; net worth stays the same.
    QCOMPARE(val.summary().total, before);
  }

  void typesChangeOnlyWithoutEntries() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const QList<AccountType> types = {AccountType::Bank, AccountType::Brokerage, AccountType::CreditCard};
    for (AccountType from : types) {
      for (AccountType to : types) {
        if (from == to)
          continue;
        const qint64 id = *db.addAccount({0, QStringLiteral("Example Account"), from, 100, 0, kOpening});
        Account a = *db.account(id);
        a.type = to;
        QVERIFY(db.updateAccount(a)); // no entries yet
        QCOMPARE(db.account(id)->type, to);
        a.type = from;
        QVERIFY(db.updateAccount(a));
        if (from == AccountType::Brokerage) {
          BrokerageEntry e;
          e.accountId = id;
          e.date = QDate(2027, 1, 2);
          e.type = QStringLiteral("fee");
          e.costBasis = 100;
          QVERIFY(db.addBrokerageEntry(e));
        } else {
          QVERIFY(add(db, id, 2, "charge", 100));
        }
        a.type = to;
        QVERIFY(!db.updateAccount(a));
        QCOMPARE(db.account(id)->type, from);
        a.type = from;
        a.name = QStringLiteral("Renamed Account");
        QVERIFY(db.updateAccount(a));
        QVERIFY(!db.deleteAccount(id));
      }
    }
  }

  void reconcileCardStatement() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 card = *db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 50000, 0, kOpening});
    const qint64 charge = add(db, card, 2, "charge", 12000);
    const qint64 payment = add(db, card, 3, "payment", -20000);
    const qint64 refund = add(db, card, 4, "refund", -1500);
    const qint64 fee = add(db, card, 5, "fee", 250);
    const qint64 later = add(db, card, 20, "charge", 7000);
    const Account a = *db.account(card);
    const QDate date(2027, 1, 15);

    QCOMPARE(reconcileCandidates(a, db.bankEntries(card), date).size(), 4);
    auto status = reconcileStatus(a, db.bankEntries(card), db.lastReconcile(card), date, Cents(40750));
    QVERIFY(!status.canFinish);
    QCOMPARE(status.startingBalance, 50000);

    for (qint64 id : {charge, payment, refund, fee})
      QVERIFY(db.setBankEntryCleared(id, true));
    status = reconcileStatus(a, db.bankEntries(card), db.lastReconcile(card), date, Cents(-40750));
    QCOMPARE(status.clearedBalance, 50000 + 12000 - 20000 - 1500 + 250);
    QVERIFY(!status.canFinish);
    status = reconcileStatus(a, db.bankEntries(card), db.lastReconcile(card), date, Cents(40750));
    QCOMPARE(status.difference, 0);
    QVERIFY(status.canFinish);
    QVERIFY(db.finishReconcile(card, date, 40750, {charge, payment, refund, fee}));
    QVERIFY(db.bankEntry(charge)->reconciled);
    QVERIFY(!db.bankEntry(later)->reconciled);
    QCOMPARE(db.lastReconcile(card)->endingBalance, 40750);
    QVERIFY(db.liveEntryHistory(EntryKind::Bank, charge).isEmpty()); // ticks are not edits

    QVERIFY(db.setBankEntryCleared(later, true));
    status = reconcileStatus(a, db.bankEntries(card), db.lastReconcile(card), QDate(2027, 1, 31), Cents(47750));
    QCOMPARE(status.startingBalance, 40750);
    QVERIFY(status.canFinish);

    const qint64 brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 0, kOpening});
    QVERIFY(!reconcileStatus(*db.account(brok), {}, std::nullopt, date, Cents(0)).canFinish);
  }

  void historyRecordsCardEditsAndDeletes() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    const qint64 card = *db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 10000, 0, kOpening});
    const qint64 id = add(db, card, 2, "charge", 4321);
    BankEntry e = *db.bankEntry(id);
    e.type = QStringLiteral("refund");
    e.amount = -4321;
    e.transferId = 3;
    QVERIFY(db.updateBankEntry(e));
    QVERIFY(db.updateBankEntry(e)); // unchanged: no new history
    auto h = db.liveEntryHistory(EntryKind::Bank, id);
    QCOMPARE(h.size(), 1);
    QVERIFY(!h.first().deleted);
    QCOMPARE(h.first().accountName, QStringLiteral("Example Card"));
    QCOMPARE(h.first().snapshot.value(QStringLiteral("account_type")).toString(), QStringLiteral("credit_card"));
    QCOMPARE(h.first().snapshot.value(QStringLiteral("type")).toString(), QStringLiteral("charge"));
    QCOMPARE(h.first().snapshot.value(QStringLiteral("amount_cents")).toInteger(), 4321);

    // If the history row cannot be written, the edit or delete rolls back.
    QVERIFY(sql(db, QStringLiteral("CREATE TRIGGER test_block_history BEFORE INSERT ON entry_history "
                                   "BEGIN SELECT RAISE(ABORT, 'blocked'); END")));
    BankEntry changed = e;
    changed.description = QStringLiteral("Should not save");
    changed.transferId.reset();
    QVERIFY(!db.updateBankEntry(changed));
    QVERIFY(!db.deleteBankEntry(id));
    QCOMPARE(db.bankEntry(id)->description, e.description);
    QVERIFY(sql(db, QStringLiteral("DROP TRIGGER test_block_history")));

    // The reverse: if the change itself fails, no history row remains.
    QVERIFY(sql(db, QStringLiteral("CREATE TRIGGER test_block_delete BEFORE DELETE ON bank_entries "
                                   "BEGIN SELECT RAISE(ABORT, 'blocked'); END")));
    QVERIFY(!db.deleteBankEntry(id));
    QCOMPARE(db.entryHistory(EntryKind::Bank, id).size(), 1);
    QVERIFY(sql(db, QStringLiteral("DROP TRIGGER test_block_delete")));

    QVERIFY(db.deleteBankEntry(id));
    QVERIFY(!db.bankEntry(id));
    const auto deleted = db.deletedEntries(card);
    QCOMPARE(deleted.size(), 1);
    QVERIFY(deleted.first().deleted);
    QCOMPARE(deleted.first().snapshot.value(QStringLiteral("type")).toString(), QStringLiteral("refund"));
    QCOMPARE(deleted.first().snapshot.value(QStringLiteral("account_type")).toString(), QStringLiteral("credit_card"));
    QCOMPARE(deleted.first().snapshot.value(QStringLiteral("amount_cents")).toInteger(), -4321);
    QCOMPARE(deleted.first().snapshot.value(QStringLiteral("transfer_id")).toInteger(), 3);
    QCOMPARE(db.entryHistoryForLife(deleted.first()).size(), 2);

    // Bank snapshots are unchanged.
    const qint64 bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 0, 0, kOpening});
    const qint64 b = add(db, bank, 2, "check", -100);
    QVERIFY(db.deleteBankEntry(b));
    QVERIFY(!db.deletedEntries(bank).first().snapshot.contains(QStringLiteral("account_type")));
  }

  void migrationFromSchema5MakesBackup() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    qint64 bank = 0, brok = 0, entry = 0;
    {
      Database db;
      create(db, path);
      bank = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, kOpening});
      brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 20000, 0, kOpening});
      entry = add(db, bank, 3, "check", -2500, qint64(1));
      BankEntry e = *db.bankEntry(entry);
      e.amount = -2600;
      QVERIFY(db.updateBankEntry(e));
      QVERIFY(db.finishReconcile(bank, QDate(2027, 1, 10), 7400, {entry}));
      BrokerageEntry b;
      b.accountId = brok;
      b.date = QDate(2027, 1, 4);
      b.type = QStringLiteral("fee");
      b.costBasis = 500;
      QVERIFY(db.addBrokerageEntry(b));
      QVERIFY(makeSchema5(db));
      QVERIFY(!db.addAccount({0, QStringLiteral("Rejected Card"), AccountType::CreditCard, 0, 0, kOpening}));
      db.close();
    }
    const QByteArray original = readAll(path);
    const QString backup = path + QStringLiteral(".pre-schema-5.bak");
    QVERIFY(!QFile::exists(backup));
    qint64 card = 0;
    {
      Database db;
      QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
      QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
      QCOMPARE(readAll(backup), original);
      QVERIFY(!readAll(backup).contains("SQLite format 3"));
      QCOMPARE(db.accounts().size(), 2);
      const auto a = *db.account(bank);
      QCOMPARE(a.name, QStringLiteral("Sample Checking"));
      QCOMPARE(a.type, AccountType::Bank);
      QCOMPARE(a.startingBalance, 10000);
      QCOMPARE(a.openingDate, kOpening);
      QCOMPARE(db.account(brok)->type, AccountType::Brokerage);
      QCOMPARE(db.bankEntries(bank).size(), 1);
      QCOMPARE(db.bankEntry(entry)->amount, -2600);
      QVERIFY(db.bankEntry(entry)->reconciled);
      QCOMPARE(db.bankEntry(entry)->transferId, std::optional<qint64>(1));
      QCOMPARE(db.reconcileHistory(bank).size(), 1);
      QCOMPARE(db.brokerageEntries(brok).size(), 1);
      QCOMPARE(db.liveEntryHistory(EntryKind::Bank, entry).size(), 1);
      QCOMPARE(scalar(db, QStringLiteral("PRAGMA foreign_keys")).toInt(), 1);
      QVERIFY(!sql(db, QStringLiteral("INSERT INTO accounts (name, type) VALUES ('Bad', 'other')")));
      // Foreign keys still refer to the rebuilt accounts table.
      QVERIFY(!sql(db, QStringLiteral("INSERT INTO bank_entries (account_id, entry_date, amount_cents) "
                                      "VALUES (9999, '2027-01-01', 1)")));
      const auto created = db.addAccount({0, QStringLiteral("Example Card"), AccountType::CreditCard, 3000, 0, kOpening});
      QVERIFY(created);
      card = *created;
      QVERIFY(add(db, card, 5, "charge", 250));
      db.close();
    }
    {
      Database db;
      QVERIFY(db.unlockEncrypted(path, kPassword));
      QCOMPARE(db.account(card)->type, AccountType::CreditCard);
      QCOMPARE(bankBalance(*db.account(card), db.bankEntries(card)), 3250);
      QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files).size(), 1);
      db.close();
    }
    // The backup is still the schema 5 ledger.
    const QString restored = dir.filePath("restored.sqlite");
    QVERIFY(QFile::copy(backup, restored));
    Database old;
    QVERIFY(old.unlockEncrypted(restored, kPassword));
    QCOMPARE(old.accounts().size(), 2);
  }

  void migrationFromSchema5NeverOverwritesBackup() {
    QTemporaryDir dir;
    const QString path = dir.filePath("ledger.sqlite");
    {
      Database db;
      create(db, path);
      QVERIFY(makeSchema5(db));
      db.close();
    }
    const QByteArray earlier("synthetic earlier backup");
    {
      QFile f(path + QStringLiteral(".pre-schema-5.bak"));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(earlier);
    }
    const QRegularExpression stamped(QStringLiteral(
        "^ledger\\.sqlite\\.pre-schema-5-\\d{8}T\\d{6}Z(-\\d+)?\\.bak$"));
    QHash<QString, QByteArray> saved;
    for (int round = 0; round < 3; ++round) {
      if (round > 0) {
        Database db;
        QVERIFY(db.unlockEncrypted(path, kPassword));
        QVERIFY(makeSchema5(db));
        db.close();
      }
      const QByteArray original = readAll(path);
      {
        Database db;
        QVERIFY2(db.unlockEncrypted(path, kPassword), qPrintable(db.lastError()));
        QCOMPARE(db.schemaVersion(), Database::kSchemaVersion);
        db.close();
      }
      int fresh = 0;
      const QStringList files = QDir(dir.path()).entryList({QStringLiteral("*.bak")}, QDir::Files);
      for (const QString &name : files) {
        const QByteArray bytes = readAll(dir.filePath(name));
        if (name == QLatin1String("ledger.sqlite.pre-schema-5.bak")) {
          QCOMPARE(bytes, earlier);
          continue;
        }
        QVERIFY2(stamped.match(name).hasMatch(), qPrintable(name));
        if (saved.contains(name)) {
          QCOMPARE(bytes, saved.value(name));
        } else {
          QCOMPARE(bytes, original);
          saved.insert(name, bytes);
          ++fresh;
        }
      }
      QCOMPARE(fresh, 1);
      QCOMPARE(files.size(), round + 2);
    }
  }
};

QTEST_GUILESS_MAIN(TstCreditCard)
#include "tst_creditcard.moc"
