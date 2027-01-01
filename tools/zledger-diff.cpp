// zledger-diff: compare two or more encrypted zledger ledgers without
// changing them. Each input is copied into a private temporary directory and
// decrypted in memory only.
#include "Database.hpp"
#include "Model.hpp"
#include "Money.hpp"
#include "version.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVariant>

#include <sodium.h>

#include <cstdio>

#ifndef Q_OS_WIN
#include <termios.h>
#include <unistd.h>
#endif

using namespace zledger;

namespace {

QTextStream &out() {
  static QTextStream s(stdout);
  return s;
}
QTextStream &err() {
  static QTextStream s(stderr);
  return s;
}

// One row: column name -> display/compare value. Null values are stored as a
// null QVariant.
using Row = QMap<QString, QVariant>;
using Table = QMap<qint64, Row>;

struct Ledger {
  QString label; // path as given
  QString copyPath;
  int schemaOnDisk = 0;
  QByteArray salt;
  std::unique_ptr<Database> db;
  QMap<QString, Table> tables;       // keyed by table name, rows by id
  QMap<QString, int> historyContent; // content key -> count
  QMap<QString, QString> historyText; // content key -> description
};

struct FieldSpec {
  const char *column;
  enum Kind { Text, Cents, Price, Shares, Flag, Id } kind;
};

struct TableSpec {
  const char *name;
  const char *title;
  QString sql;
  QVector<FieldSpec> fields;
};

QVector<TableSpec> tableSpecs() {
  return {
      {"accounts", "Accounts",
       "SELECT id, name, type, starting_balance_cents, sort_order, opening_date FROM accounts",
       {{"name", FieldSpec::Text},
        {"type", FieldSpec::Text},
        {"starting_balance_cents", FieldSpec::Cents},
        {"sort_order", FieldSpec::Id},
        {"opening_date", FieldSpec::Text}}},
      {"bank_entries", "Bank and credit card entries",
       "SELECT id, account_id, entry_date, type, number, description, amount_cents, cleared, reconciled, notes, "
       "category, transfer_id FROM bank_entries",
       {{"account_id", FieldSpec::Id},
        {"entry_date", FieldSpec::Text},
        {"type", FieldSpec::Text},
        {"number", FieldSpec::Text},
        {"description", FieldSpec::Text},
        {"amount_cents", FieldSpec::Cents},
        {"cleared", FieldSpec::Flag},
        {"reconciled", FieldSpec::Flag},
        {"notes", FieldSpec::Text},
        {"category", FieldSpec::Text},
        {"transfer_id", FieldSpec::Id}}},
      {"brokerage_entries", "Brokerage entries",
       "SELECT id, account_id, entry_date, type, description, symbol, security_id, shares_e6, price_e4, "
       "cost_basis_cents, fees_cents, cash_amount_cents, notes FROM brokerage_entries",
       {{"account_id", FieldSpec::Id},
        {"entry_date", FieldSpec::Text},
        {"type", FieldSpec::Text},
        {"description", FieldSpec::Text},
        {"symbol", FieldSpec::Text},
        {"security_id", FieldSpec::Id},
        {"shares_e6", FieldSpec::Shares},
        {"price_e4", FieldSpec::Price},
        {"cost_basis_cents", FieldSpec::Cents},
        {"fees_cents", FieldSpec::Cents},
        {"cash_amount_cents", FieldSpec::Cents},
        {"notes", FieldSpec::Text}}},
      {"transfers", "Transfers", "SELECT id, created_at FROM transfers", {{"created_at", FieldSpec::Id}}},
      {"securities", "Holdings",
       "SELECT id, ticker, name, price_mode, manual_price_e4, manual_price_as_of FROM securities",
       {{"ticker", FieldSpec::Text},
        {"name", FieldSpec::Text},
        {"price_mode", FieldSpec::Text},
        {"manual_price_e4", FieldSpec::Price},
        {"manual_price_as_of", FieldSpec::Text}}},
      {"reconcile_history", "Reconcile history",
       "SELECT id, account_id, statement_date, ending_balance_cents, finished_at FROM reconcile_history",
       {{"account_id", FieldSpec::Id},
        {"statement_date", FieldSpec::Text},
        {"ending_balance_cents", FieldSpec::Cents},
        {"finished_at", FieldSpec::Id}}},
  };
}

QString display(const QVariant &v, FieldSpec::Kind kind) {
  if (!v.isValid() || v.isNull())
    return QStringLiteral("(none)");
  switch (kind) {
  case FieldSpec::Cents:
    return formatCents(v.toLongLong());
  case FieldSpec::Price:
    return formatPriceE4(v.toLongLong());
  case FieldSpec::Shares:
    return formatSharesE6(v.toLongLong());
  case FieldSpec::Flag:
    return v.toInt() ? QStringLiteral("yes") : QStringLiteral("no");
  case FieldSpec::Id:
  case FieldSpec::Text:
    break;
  }
  const QString s = v.toString();
  return s.isEmpty() ? QStringLiteral("(empty)") : s;
}

QString fieldLabel(const QString &column) {
  QString s = column;
  for (const char *suffix : {"_cents", "_e4", "_e6"})
    if (s.endsWith(QLatin1String(suffix)))
      s.chop(static_cast<qsizetype>(qstrlen(suffix)));
  s.replace(QLatin1Char('_'), QLatin1Char(' '));
  return s;
}

bool sameValue(const QVariant &a, const QVariant &b) {
  const bool an = !a.isValid() || a.isNull();
  const bool bn = !b.isValid() || b.isNull();
  if (an || bn)
    return an && bn;
  return a.toString() == b.toString();
}

bool loadTables(Ledger &l, QString *error) {
  for (const TableSpec &spec : tableSpecs()) {
    QSqlQuery q(l.db->db());
    if (!q.exec(spec.sql)) {
      *error = QStringLiteral("Cannot read %1 from %2: %3").arg(QLatin1String(spec.name), l.label, q.lastError().text());
      return false;
    }
    Table t;
    while (q.next()) {
      Row r;
      for (const FieldSpec &f : spec.fields)
        r.insert(QLatin1String(f.column), q.value(QLatin1String(f.column)));
      t.insert(q.value(0).toLongLong(), r);
    }
    l.tables.insert(QLatin1String(spec.name), t);
  }
  // Entry history: matched by content, because history ids are local to each file.
  QSqlQuery q(l.db->db());
  if (!q.exec(QStringLiteral("SELECT entry_id, account_id, account_name, entry_kind, change_type, changed_at, snapshot "
                             "FROM entry_history"))) {
    *error = QStringLiteral("Cannot read entry_history from %1: %2").arg(l.label, q.lastError().text());
    return false;
  }
  while (q.next()) {
    QStringList parts;
    for (int c = 0; c < 7; ++c)
      parts << q.value(c).toString();
    const QString key = QString::fromLatin1(
        QJsonDocument(QJsonArray::fromStringList(parts)).toJson(QJsonDocument::Compact));
    l.historyContent[key] += 1;
    l.historyText[key] = QStringLiteral("%1 entry %2 (%3), %4 at %5")
                             .arg(q.value(3).toString())
                             .arg(q.value(0).toLongLong())
                             .arg(q.value(2).toString(), q.value(4).toString(), q.value(5).toString());
  }
  return true;
}

QString describeRow(const TableSpec &spec, qint64 id, const Row &r) {
  QStringList parts;
  parts << QStringLiteral("id %1").arg(id);
  for (const FieldSpec &f : spec.fields) {
    const QVariant v = r.value(QLatin1String(f.column));
    if ((!v.isValid() || v.isNull()) && f.kind != FieldSpec::Cents)
      continue;
    if (f.kind == FieldSpec::Text && v.toString().isEmpty())
      continue;
    parts << QStringLiteral("%1 %2").arg(fieldLabel(QLatin1String(f.column)), display(v, f.kind));
  }
  return parts.join(QStringLiteral(", "));
}

// Same id, but the rows look like different entries rather than an edit.
bool looksUnrelated(const QString &table, const Row &a, const Row &b) {
  auto differs = [&](const char *c) { return !sameValue(a.value(QLatin1String(c)), b.value(QLatin1String(c))); };
  if (table == QLatin1String("bank_entries"))
    return differs("account_id") || (differs("entry_date") && differs("amount_cents") && differs("description"));
  if (table == QLatin1String("brokerage_entries"))
    return differs("account_id") || (differs("entry_date") && differs("symbol") && differs("type"));
  if (table == QLatin1String("accounts"))
    return differs("name") && differs("type");
  if (table == QLatin1String("securities"))
    return differs("ticker") && differs("name");
  if (table == QLatin1String("reconcile_history"))
    return differs("account_id");
  return false;
}

QString readPasswordFromStdin(bool *ok) {
  static QStringList lines;
  static bool loaded = false;
  if (!loaded) {
    QFile in;
    (void)in.open(stdin, QIODevice::ReadOnly);
    QTextStream ts(&in);
    while (!ts.atEnd())
      lines << ts.readLine();
    loaded = true;
  }
  if (lines.isEmpty()) {
    *ok = false;
    return {};
  }
  *ok = true;
  return lines.takeFirst();
}

QString promptPassword(const QString &prompt, bool *ok) {
#ifdef Q_OS_WIN
  Q_UNUSED(prompt);
  *ok = false;
  return {};
#else
  FILE *tty = fopen("/dev/tty", "r+");
  if (!tty) {
    *ok = false;
    err() << "zledger-diff: no terminal to ask for the password; use --password-stdin\n";
    return {};
  }
  termios oldt{};
  const int fd = fileno(tty);
  tcgetattr(fd, &oldt);
  termios newt = oldt;
  newt.c_lflag &= ~static_cast<tcflag_t>(ECHO);
  tcsetattr(fd, TCSAFLUSH, &newt);
  std::fputs(qPrintable(prompt), tty);
  std::fflush(tty);
  QByteArray buf;
  int c;
  while ((c = std::fgetc(tty)) != EOF && c != '\n')
    buf.append(static_cast<char>(c));
  tcsetattr(fd, TCSAFLUSH, &oldt);
  std::fputs("\n", tty);
  fclose(tty);
  QString pw = QString::fromUtf8(buf);
  sodium_memzero(buf.data(), static_cast<size_t>(buf.size()));
  *ok = true;
  return pw;
#endif
}

} // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName(QStringLiteral("zledger-diff"));
  QCoreApplication::setApplicationVersion(QLatin1String(kVersionString));

  QCommandLineParser parser;
  parser.setApplicationDescription(
      QStringLiteral("Compare encrypted zledger ledgers without changing them.\n"
                     "Exit status: 0 identical, 1 differences found, 2 error."));
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption({QStringLiteral("base"), QStringLiteral("The ledger to compare against (the accurate base)."),
                    QStringLiteral("file")});
  parser.addOption({QStringLiteral("other"), QStringLiteral("A ledger to compare with the base (repeatable)."),
                    QStringLiteral("file")});
  parser.addOption({QStringLiteral("json"), QStringLiteral("Print the result as JSON.")});
  parser.addOption({QStringLiteral("password-stdin"),
                    QStringLiteral("Read passwords from standard input, one per line, instead of prompting.")});
  parser.process(app);

  const bool json = parser.isSet(QStringLiteral("json"));
  const bool stdinPw = parser.isSet(QStringLiteral("password-stdin"));
  QStringList inputs;
  if (parser.isSet(QStringLiteral("base")))
    inputs << parser.value(QStringLiteral("base"));
  inputs << parser.values(QStringLiteral("other"));
  if (!parser.isSet(QStringLiteral("base")) && inputs.isEmpty())
    inputs = parser.positionalArguments();
  if (inputs.size() < 2) {
    err() << "usage: zledger-diff --base BASE --other OTHER [--other OTHER...] [--json] [--password-stdin]\n";
    return 2;
  }
  if (sodium_init() < 0) {
    err() << "zledger-diff: cannot initialize libsodium\n";
    return 2;
  }

  QTemporaryDir temp;
  if (!temp.isValid()) {
    err() << "zledger-diff: cannot create a temporary directory\n";
    return 2;
  }
  QFile::setPermissions(temp.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

  std::vector<Ledger> ledgers;
  for (qsizetype i = 0; i < inputs.size(); ++i) {
    Ledger l;
    l.label = inputs[i];
    const QFileInfo info(l.label);
    if (!info.exists() || !info.isFile()) {
      err() << "zledger-diff: cannot read " << l.label << ": no such file\n";
      return 2;
    }
    l.copyPath = temp.filePath(QStringLiteral("ledger-%1.sqlite").arg(i));
    if (!QFile::copy(info.absoluteFilePath(), l.copyPath)) {
      err() << "zledger-diff: cannot copy " << l.label << " to the temporary directory\n";
      return 2;
    }
    QFile::setPermissions(l.copyPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    l.salt = Database::encryptedLedgerSalt(l.copyPath);
    if (l.salt.isEmpty()) {
      err() << "zledger-diff: " << l.label << " is not a zledger ledger file\n";
      return 2;
    }
    ledgers.push_back(std::move(l));
  }

  // Passwords: one prompt, reused for every file with the same salt; a file
  // with a different salt gets its own prompt.
  QMap<QByteArray, QString> bySalt;
  for (Ledger &l : ledgers) {
    QString pw;
    if (bySalt.contains(l.salt)) {
      pw = bySalt.value(l.salt);
    } else {
      bool ok = false;
      pw = stdinPw ? readPasswordFromStdin(&ok)
                   : promptPassword(QStringLiteral("Password for %1: ").arg(l.label), &ok);
      if (!ok) {
        err() << "zledger-diff: no password given for " << l.label << "\n";
        return 2;
      }
    }
    l.db = std::make_unique<Database>();
    bool opened = l.db->openEncryptedReadOnly(l.copyPath, pw, &l.schemaOnDisk);
    if (!opened && l.db->unlockRejected() && bySalt.contains(l.salt) && !stdinPw) {
      // Same salt usually means the same password, but not always.
      bool ok = false;
      pw = promptPassword(QStringLiteral("Password for %1: ").arg(l.label), &ok);
      if (ok)
        opened = l.db->openEncryptedReadOnly(l.copyPath, pw, &l.schemaOnDisk);
    }
    if (!opened) {
      err() << "zledger-diff: cannot open " << l.label << ": " << l.db->lastError() << "\n";
      return 2;
    }
    bySalt.insert(l.salt, pw);
    QString error;
    if (!loadTables(l, &error)) {
      err() << "zledger-diff: " << error << "\n";
      return 2;
    }
  }
  for (auto it = bySalt.begin(); it != bySalt.end(); ++it)
    it.value().fill(QChar(0));
  bySalt.clear();

  const Ledger &base = ledgers[0];
  bool different = false;
  QJsonArray comparisons;
  QString text;

  for (size_t k = 1; k < ledgers.size(); ++k) {
    const Ledger &o = ledgers[k];
    QJsonObject cmp;
    cmp.insert(QStringLiteral("other"), o.label);
    cmp.insert(QStringLiteral("other_schema_on_disk"), o.schemaOnDisk);
    QJsonObject tablesJson;
    QString section = QStringLiteral("=== %1 compared with base %2 ===\n").arg(o.label, base.label);
    if (base.schemaOnDisk != Database::kSchemaVersion || o.schemaOnDisk != Database::kSchemaVersion)
      section += QStringLiteral("Schema on disk: base %1, other %2 (older schemas are migrated in memory only)\n")
                     .arg(base.schemaOnDisk)
                     .arg(o.schemaOnDisk);
    bool cmpDiff = false;
    QStringList warnings;

    for (const TableSpec &spec : tableSpecs()) {
      const QString name = QLatin1String(spec.name);
      const Table &bt = base.tables.value(name);
      const Table &ot = o.tables.value(name);
      QStringList onlyBase, onlyOther, changed;
      QJsonArray jb, jo, jc;
      for (auto it = bt.constBegin(); it != bt.constEnd(); ++it) {
        if (!ot.contains(it.key())) {
          onlyBase << QStringLiteral("  ") + describeRow(spec, it.key(), it.value());
          jb.append(QJsonObject{{QStringLiteral("id"), it.key()},
                                {QStringLiteral("row"), describeRow(spec, it.key(), it.value())}});
          continue;
        }
        const Row &br = it.value();
        const Row &orr = ot.value(it.key());
        QStringList diffs;
        QJsonArray fd;
        for (const FieldSpec &f : spec.fields) {
          const QString col = QLatin1String(f.column);
          if (!sameValue(br.value(col), orr.value(col))) {
            diffs << QStringLiteral("      %1: base %2 | other %3")
                         .arg(fieldLabel(col), display(br.value(col), f.kind), display(orr.value(col), f.kind));
            fd.append(QJsonObject{{QStringLiteral("field"), col},
                                  {QStringLiteral("base"), display(br.value(col), f.kind)},
                                  {QStringLiteral("other"), display(orr.value(col), f.kind)}});
          }
        }
        if (!diffs.isEmpty()) {
          QString head = QStringLiteral("  id %1").arg(it.key());
          if (looksUnrelated(name, br, orr)) {
            head += QStringLiteral("  [warning: same id but unrelated content?]");
            warnings << QStringLiteral("%1 id %2 has the same id in both ledgers but looks like a different row")
                            .arg(name)
                            .arg(it.key());
          }
          changed << head + QStringLiteral("\n") + diffs.join(QStringLiteral("\n"));
          jc.append(QJsonObject{{QStringLiteral("id"), it.key()}, {QStringLiteral("fields"), fd},
                                {QStringLiteral("possibly_unrelated"), looksUnrelated(name, br, orr)}});
        }
      }
      for (auto it = ot.constBegin(); it != ot.constEnd(); ++it) {
        if (!bt.contains(it.key())) {
          onlyOther << QStringLiteral("  ") + describeRow(spec, it.key(), it.value());
          jo.append(QJsonObject{{QStringLiteral("id"), it.key()},
                                {QStringLiteral("row"), describeRow(spec, it.key(), it.value())}});
        }
      }
      tablesJson.insert(name, QJsonObject{{QStringLiteral("only_in_base"), jb},
                                          {QStringLiteral("only_in_other"), jo},
                                          {QStringLiteral("changed"), jc}});
      section += QStringLiteral("\n%1\n").arg(QLatin1String(spec.title));
      if (onlyBase.isEmpty() && onlyOther.isEmpty() && changed.isEmpty()) {
        section += QStringLiteral("  identical (%1 rows)\n").arg(bt.size());
        continue;
      }
      cmpDiff = true;
      if (!onlyOther.isEmpty())
        section += QStringLiteral("  Only in %1 (%2):\n").arg(o.label).arg(onlyOther.size()) +
                   onlyOther.join(QStringLiteral("\n")) + QStringLiteral("\n");
      if (!onlyBase.isEmpty())
        section += QStringLiteral("  Only in base %1 (%2):\n").arg(base.label).arg(onlyBase.size()) +
                   onlyBase.join(QStringLiteral("\n")) + QStringLiteral("\n");
      if (!changed.isEmpty())
        section += QStringLiteral("  Same id, different fields (%1):\n").arg(changed.size()) +
                   changed.join(QStringLiteral("\n")) + QStringLiteral("\n");
    }

    // Entry history, matched by content.
    QStringList hBase, hOther;
    QJsonArray hjb, hjo;
    for (auto it = base.historyContent.constBegin(); it != base.historyContent.constEnd(); ++it) {
      const int extra = it.value() - o.historyContent.value(it.key(), 0);
      for (int n = 0; n < extra; ++n) {
        hBase << QStringLiteral("  ") + base.historyText.value(it.key());
        hjb.append(base.historyText.value(it.key()));
      }
    }
    for (auto it = o.historyContent.constBegin(); it != o.historyContent.constEnd(); ++it) {
      const int extra = it.value() - base.historyContent.value(it.key(), 0);
      for (int n = 0; n < extra; ++n) {
        hOther << QStringLiteral("  ") + o.historyText.value(it.key());
        hjo.append(o.historyText.value(it.key()));
      }
    }
    tablesJson.insert(QStringLiteral("entry_history"),
                      QJsonObject{{QStringLiteral("only_in_base"), hjb}, {QStringLiteral("only_in_other"), hjo}});
    section += QStringLiteral("\nEntry history (matched by content)\n");
    if (hBase.isEmpty() && hOther.isEmpty()) {
      section += QStringLiteral("  identical\n");
    } else {
      cmpDiff = true;
      if (!hOther.isEmpty())
        section += QStringLiteral("  Only in %1 (%2):\n").arg(o.label).arg(hOther.size()) +
                   hOther.join(QStringLiteral("\n")) + QStringLiteral("\n");
      if (!hBase.isEmpty())
        section += QStringLiteral("  Only in base %1 (%2):\n").arg(base.label).arg(hBase.size()) +
                   hBase.join(QStringLiteral("\n")) + QStringLiteral("\n");
    }
    if (!warnings.isEmpty()) {
      section += QStringLiteral("\nWarnings:\n");
      for (const QString &w : warnings)
        section += QStringLiteral("  ") + w + QStringLiteral("\n");
    }
    section += cmpDiff ? QStringLiteral("\nResult: differences found.\n") : QStringLiteral("\nResult: identical.\n");
    different = different || cmpDiff;
    cmp.insert(QStringLiteral("tables"), tablesJson);
    cmp.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    cmp.insert(QStringLiteral("identical"), !cmpDiff);
    comparisons.append(cmp);
    text += section + QStringLiteral("\n");
  }

  if (json) {
    QJsonObject root;
    root.insert(QStringLiteral("base"), base.label);
    root.insert(QStringLiteral("base_schema_on_disk"), base.schemaOnDisk);
    root.insert(QStringLiteral("comparisons"), comparisons);
    root.insert(QStringLiteral("identical"), !different);
    out() << QJsonDocument(root).toJson(QJsonDocument::Indented);
  } else {
    out() << QStringLiteral("Base: %1 (schema %2 on disk)\n\n").arg(base.label).arg(base.schemaOnDisk) << text;
  }
  out().flush();

  for (Ledger &l : ledgers)
    l.db->close();
  return different ? 1 : 0;
}
