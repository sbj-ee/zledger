// Tests for zledger-diff. All ledgers are synthetic, created here with test
// passwords in a temporary directory.
#include "Auth.hpp"
#include "Database.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
const QString kPassword = QStringLiteral("synthetic diff password");
const QString kOtherPassword = QStringLiteral("synthetic other password");

QByteArray readAll(const QString &path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QStringList dirEntries(const QString &dir) {
  return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
}

struct Run {
  int code = -1;
  QString out;
  QString err;
};

Run runDiff(const QStringList &args, const QStringList &passwords) {
  QProcess p;
  p.start(QStringLiteral(ZLEDGER_DIFF_BINARY), args);
  p.write(passwords.join(QLatin1Char('\n')).toUtf8() + '\n');
  p.closeWriteChannel();
  p.waitForFinished(120000);
  Run r;
  r.code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
  r.out = QString::fromUtf8(p.readAllStandardOutput());
  r.err = QString::fromUtf8(p.readAllStandardError());
  return r;
}

qint64 addBank(Database &db, qint64 account, const QDate &date, const QString &desc, Cents amount) {
  BankEntry e;
  e.accountId = account;
  e.date = date;
  e.description = desc;
  e.amount = amount;
  return db.addBankEntry(e).value_or(0);
}
} // namespace

class TstDiff : public QObject {
  Q_OBJECT
private:
  QTemporaryDir m_dir;

  QString path(const QString &name) const { return m_dir.filePath(name); }

  // Creates a ledger with a checking account, a brokerage account, and a few entries.
  void makeBase(const QString &file, const QString &password = kPassword) {
    Database db;
    db.attachEncryptedPath(path(file));
    AuthManager auth(db);
    QVERIFY(auth.setUp(password));
    QCOMPARE(auth.signIn(password, QString(), 1000), SignInResult::Ok);
    const qint64 checking = *db.addAccount({0, QStringLiteral("Sample Checking"), AccountType::Bank, 10000, 0, {}});
    const qint64 brok = *db.addAccount({0, QStringLiteral("Sample Brokerage"), AccountType::Brokerage, 0, 1, {}});
    QVERIFY(addBank(db, checking, QDate(2026, 12, 1), QStringLiteral("Synthetic Grocer"), -4567));
    QVERIFY(addBank(db, checking, QDate(2026, 12, 2), QStringLiteral("Synthetic Paycheck"), 250000));
    BrokerageEntry b;
    b.accountId = brok;
    b.date = QDate(2026, 12, 3);
    b.type = QStringLiteral("buy");
    b.symbol = QStringLiteral("SYNT");
    b.shares = 1500000;
    b.pricePerShare = 123400;
    QVERIFY(db.addBrokerageEntry(b));
    QVERIFY(db.save(true));
    db.close();
  }

  void copy(const QString &from, const QString &to) { QVERIFY(QFile::copy(path(from), path(to))); }

  void modify(const QString &file, const std::function<void(Database &)> &fn, const QString &password = kPassword) {
    Database db;
    QVERIFY2(db.unlockEncrypted(path(file), password), qPrintable(db.lastError()));
    fn(db);
    QVERIFY(db.save(true));
    db.close();
  }

private slots:
  void initTestCase() {
    QVERIFY(m_dir.isValid());
    makeBase(QStringLiteral("base.sqlite"));
  }

  void identical() {
    copy(QStringLiteral("base.sqlite"), QStringLiteral("same.sqlite"));
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("same.sqlite"), "--password-stdin"},
                          {kPassword});
    QVERIFY2(r.code == 0, qPrintable(r.out + r.err));
    QVERIFY(r.out.contains(QStringLiteral("Result: identical.")));
  }

  void added() {
    copy(QStringLiteral("base.sqlite"), QStringLiteral("added.sqlite"));
    modify(QStringLiteral("added.sqlite"), [](Database &db) {
      const qint64 checking = db.accounts().first().id;
      QVERIFY(addBank(db, checking, QDate(2027, 1, 1), QStringLiteral("Synthetic Vertex Entry"), -1234));
    });
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("added.sqlite"), "--password-stdin"},
                          {kPassword});
    QVERIFY2(r.code == 1, qPrintable(r.out + r.err));
    QVERIFY2(r.out.contains(QStringLiteral("Only in")) && r.out.contains(QStringLiteral("Synthetic Vertex Entry")),
             qPrintable(r.out));
    QVERIFY2(r.out.contains(QStringLiteral("-$12.34")), qPrintable(r.out));

    const Run j = runDiff(
        {"--base", path("base.sqlite"), "--other", path("added.sqlite"), "--password-stdin", "--json"}, {kPassword});
    QCOMPARE(j.code, 1);
    const QJsonObject root = QJsonDocument::fromJson(j.out.toUtf8()).object();
    QCOMPARE(root.value(QStringLiteral("identical")).toBool(), false);
    const QJsonObject bank = root.value(QStringLiteral("comparisons"))
                                 .toArray()
                                 .first()
                                 .toObject()
                                 .value(QStringLiteral("tables"))
                                 .toObject()
                                 .value(QStringLiteral("bank_entries"))
                                 .toObject();
    QCOMPARE(bank.value(QStringLiteral("only_in_other")).toArray().size(), 1);
  }

  void changedAndDeleted() {
    copy(QStringLiteral("base.sqlite"), QStringLiteral("changed.sqlite"));
    modify(QStringLiteral("changed.sqlite"), [](Database &db) {
      const qint64 checking = db.accounts().first().id;
      auto entries = db.bankEntries(checking);
      QCOMPARE(entries.size(), 2);
      BankEntry e = entries.first();
      e.amount = -4599;
      e.notes = QStringLiteral("synthetic edited note");
      QVERIFY(db.updateBankEntry(e));
      QVERIFY(db.deleteBankEntry(entries.last().id));
    });
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("changed.sqlite"), "--password-stdin"},
                          {kPassword});
    QVERIFY2(r.code == 1, qPrintable(r.out + r.err));
    QVERIFY2(r.out.contains(QStringLiteral("Same id, different fields")), qPrintable(r.out));
    QVERIFY2(r.out.contains(QStringLiteral("amount: base -$45.67 | other -$45.99")), qPrintable(r.out));
    QVERIFY2(r.out.contains(QStringLiteral("Only in base")), qPrintable(r.out));
    QVERIFY2(r.out.contains(QStringLiteral("Synthetic Paycheck")), qPrintable(r.out));
    // The edit and the delete each add a history row on the other side.
    QVERIFY2(r.out.contains(QStringLiteral("Entry history")), qPrintable(r.out));
    QVERIFY2(r.out.contains(QStringLiteral("edit at")) || r.out.contains(QStringLiteral("delete at")),
             qPrintable(r.out));
  }

  void differentPasswords() {
    makeBase(QStringLiteral("otherpw.sqlite"), kOtherPassword);
    QVERIFY(Database::encryptedLedgerSalt(path("base.sqlite")) !=
            Database::encryptedLedgerSalt(path("otherpw.sqlite")));
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("otherpw.sqlite"), "--password-stdin"},
                          {kPassword, kOtherPassword});
    QVERIFY2(r.code == 0, qPrintable(r.out + r.err));

    // Only the first password: the second file cannot be opened, exit 2.
    const Run bad = runDiff({"--base", path("base.sqlite"), "--other", path("otherpw.sqlite"), "--password-stdin"},
                            {kPassword});
    QCOMPARE(bad.code, 2);
    QVERIFY2(bad.err.contains(QStringLiteral("no password given")), qPrintable(bad.err));
  }

  void olderSchema() {
    copy(QStringLiteral("base.sqlite"), QStringLiteral("schema4.sqlite"));
    modify(QStringLiteral("schema4.sqlite"), [](Database &db) {
      QSqlQuery q(db.db());
      QVERIFY(q.exec(QStringLiteral("DROP TABLE entry_history")));
      QVERIFY(q.exec(QStringLiteral("PRAGMA user_version = 4")));
    });
    const QByteArray before = readAll(path("schema4.sqlite"));
    const QStringList entriesBefore = dirEntries(m_dir.path());
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("schema4.sqlite"), "--password-stdin"},
                          {kPassword});
    QVERIFY2(r.code == 0, qPrintable(r.out + r.err));
    QVERIFY2(r.out.contains(QStringLiteral("other 4")), qPrintable(r.out));
    QCOMPARE(readAll(path("schema4.sqlite")), before);
    QCOMPARE(dirEntries(m_dir.path()), entriesBefore);
  }

  void originalsUntouched() {
    copy(QStringLiteral("base.sqlite"), QStringLiteral("untouched.sqlite"));
    modify(QStringLiteral("untouched.sqlite"), [](Database &db) {
      QVERIFY(addBank(db, db.accounts().first().id, QDate(2027, 1, 1), QStringLiteral("Synthetic Extra"), -100));
    });
    const QStringList entriesBefore = dirEntries(m_dir.path());
    const QByteArray baseBefore = readAll(path("base.sqlite"));
    const QByteArray otherBefore = readAll(path("untouched.sqlite"));
    const auto baseTime = QFileInfo(path("base.sqlite")).lastModified();
    // Make the originals read-only, as an archive would be.
    QVERIFY(QFile::setPermissions(path("base.sqlite"), QFileDevice::ReadOwner));
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("untouched.sqlite"), "--password-stdin"},
                          {kPassword});
    QVERIFY(QFile::setPermissions(path("base.sqlite"), QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    QVERIFY2(r.code == 1, qPrintable(r.out + r.err));
    QCOMPARE(readAll(path("base.sqlite")), baseBefore);
    QCOMPARE(readAll(path("untouched.sqlite")), otherBefore);
    QCOMPARE(QFileInfo(path("base.sqlite")).lastModified(), baseTime);
    QCOMPARE(dirEntries(m_dir.path()), entriesBefore);
    for (const QString &n : dirEntries(m_dir.path())) {
      QVERIFY2(!n.endsWith(QStringLiteral(".lock")), qPrintable(n));
      QVERIFY2(!n.contains(QStringLiteral(".bak")), qPrintable(n));
      QVERIFY2(!n.endsWith(QStringLiteral(".lockout")), qPrintable(n));
    }
  }

  void wrongPassword() {
    const Run r = runDiff({"--base", path("base.sqlite"), "--other", path("base.sqlite"), "--password-stdin"},
                          {QStringLiteral("synthetic wrong password")});
    QCOMPARE(r.code, 2);
  }

  void usage() {
    const Run r = runDiff({"--base", path("base.sqlite"), "--password-stdin"}, {kPassword});
    QCOMPARE(r.code, 2);
  }
};

QTEST_GUILESS_MAIN(TstDiff)
#include "tst_diff.moc"
