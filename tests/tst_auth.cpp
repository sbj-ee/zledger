#include "Auth.hpp"
#include "Database.hpp"

#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

using namespace zledger;

namespace {
// Synthetic test password only.
const QString kPassword = QStringLiteral("correct horse battery staple");
} // namespace

class TstAuth : public QObject {
  Q_OBJECT
private slots:
  void hashVerify() {
    const QString h = PasswordHasher::hash(kPassword);
    QVERIFY(h.startsWith(QStringLiteral("$argon2id$")));
    QVERIFY(PasswordHasher::verify(h, kPassword));
    QVERIFY(!PasswordHasher::verify(h, QStringLiteral("correct horse battery stapl")));
    QVERIFY(!PasswordHasher::verify(h, QString()));
    QVERIFY(!PasswordHasher::verify(QString(), kPassword));
    QVERIFY(!PasswordHasher::verify(QStringLiteral("plaintext"), kPassword));
    // Salted: two hashes of the same password differ.
    QVERIFY(PasswordHasher::hash(kPassword) != h);
    QVERIFY(!PasswordHasher::needsRehash(h));
  }

  void firstRunSetupHasNoDefaults() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    AuthManager auth(db);
    QVERIFY(!auth.isSetUp());
    QCOMPARE(auth.signIn(QString(), QString(), 1000), SignInResult::NotSetUp);
    QCOMPARE(auth.signIn(QStringLiteral("admin"), QString(), 1000), SignInResult::NotSetUp);
    QString err;
    QVERIFY(!auth.setUp(QStringLiteral("short"), &err));
    QVERIFY(auth.setUp(kPassword, &err));
    QVERIFY(auth.isSetUp());
    QVERIFY(!auth.setUp(QStringLiteral("another password here"), &err)); // single user
    QCOMPARE(auth.signIn(kPassword, QString(), 1000), SignInResult::Ok);
  }

  void lockoutBackoffPersistsAcrossRestarts() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("ledger.sqlite"));
    qint64 now = 1000000;
    {
      Database db;
      db.attachEncryptedPath(path);
      AuthManager auth(db);
      QVERIFY(auth.setUp(kPassword));
      for (int i = 1; i <= AuthManager::kFreeAttempts; ++i) {
        QCOMPARE(auth.signIn(QStringLiteral("wrong password"), QString(), now), SignInResult::WrongPassword);
        QCOMPARE(auth.lockedUntil(), 0);
      }
      QCOMPARE(auth.signIn(QStringLiteral("wrong password"), QString(), now), SignInResult::WrongPassword);
      QCOMPARE(auth.lockedUntil(), now + 30);
      // While locked, even the right password is refused and not counted.
      QCOMPARE(auth.signIn(kPassword, QString(), now + 10), SignInResult::LockedOut);
      QCOMPARE(auth.failedAttempts(), 5);
    }
    {
      // Restart: lockout still in force.
      Database db;
      db.attachEncryptedPath(path);
      AuthManager auth(db);
      QCOMPARE(auth.signIn(kPassword, QString(), now + 20), SignInResult::LockedOut);
      now += 31;
      QCOMPARE(auth.signIn(QStringLiteral("wrong password"), QString(), now), SignInResult::WrongPassword);
      QCOMPARE(auth.lockedUntil(), now + 60); // doubled
      now += 61;
      QCOMPARE(auth.signIn(QStringLiteral("wrong password"), QString(), now), SignInResult::WrongPassword);
      QCOMPARE(auth.lockedUntil(), now + 120);
      now += 121;
      QCOMPARE(auth.signIn(kPassword, QString(), now), SignInResult::Ok);
      QCOMPARE(auth.failedAttempts(), 0);
    }
    QCOMPARE(AuthManager::lockSecondsFor(4), 0);
    QCOMPARE(AuthManager::lockSecondsFor(5), 30);
    QCOMPARE(AuthManager::lockSecondsFor(6), 60);
    QCOMPARE(AuthManager::lockSecondsFor(50), 3600); // capped
  }

  void idleTimeout() {
    Session s(15);
    const QDateTime t0 = QDateTime::fromSecsSinceEpoch(1000000, QTimeZone::utc());
    QVERIFY(!s.isUnlocked());
    QVERIFY(!s.checkIdle(t0));
    s.unlock(t0);
    QVERIFY(s.checkIdle(t0.addSecs(14 * 60)));
    s.noteActivity(t0.addSecs(14 * 60));
    QVERIFY(s.checkIdle(t0.addSecs(28 * 60)));
    QVERIFY(!s.checkIdle(t0.addSecs(29 * 60))); // 15 min idle -> locked
    QVERIFY(!s.isUnlocked());

    s.setIdleTimeoutMinutes(0); // 0 disables auto-lock
    s.unlock(t0);
    QVERIFY(s.checkIdle(t0.addDays(2)));
    s.lock();
    QVERIFY(!s.isUnlocked());
    s.noteActivity(t0.addDays(3)); // activity while locked does nothing
    QVERIFY(!s.isUnlocked());
  }

  // RFC 6238 Appendix B test vectors (SHA-1 secret "12345678901234567890").
  void totpRfc6238Vectors_data() {
    QTest::addColumn<qint64>("time");
    QTest::addColumn<QString>("expected");
    QTest::newRow("59") << qint64(59) << QStringLiteral("94287082");
    QTest::newRow("1111111109") << qint64(1111111109) << QStringLiteral("07081804");
    QTest::newRow("1111111111") << qint64(1111111111) << QStringLiteral("14050471");
    QTest::newRow("1234567890") << qint64(1234567890) << QStringLiteral("89005924");
    QTest::newRow("2000000000") << qint64(2000000000) << QStringLiteral("69279037");
    QTest::newRow("20000000000") << qint64(20000000000LL) << QStringLiteral("65353130");
  }

  void totpRfc6238Vectors() {
    QFETCH(qint64, time);
    QFETCH(QString, expected);
    const QByteArray secret("12345678901234567890");
    QCOMPARE(Totp::formatCode(Totp::code(secret, time, 8), 8), expected);
  }

  void base32() {
    const QByteArray secret("12345678901234567890");
    QCOMPARE(Totp::base32Encode(secret), QStringLiteral("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ"));
    QCOMPARE(Totp::base32Decode(QStringLiteral("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ")), secret);
    QCOMPARE(Totp::base32Decode(QStringLiteral("gezd gnbv gy3t qojq gezd gnbv gy3t qojq")), secret);
  }

  void totpOptionalAndReplayProtected() {
    Database db;
    QVERIFY(db.open(QStringLiteral(":memory:")));
    AuthManager auth(db);
    QVERIFY(auth.setUp(kPassword));
    QVERIFY(!auth.totpEnabled()); // off by default
    const qint64 now = 1234567890;
    QCOMPARE(auth.signIn(kPassword, QString(), now), SignInResult::Ok);

    const QByteArray secret("12345678901234567890");
    QString err;
    QVERIFY(!auth.enableTotp(secret, QStringLiteral("000000"), now, &err));
    const QString code = Totp::formatCode(Totp::code(secret, now));
    QVERIFY(auth.enableTotp(secret, code, now, &err));
    QVERIFY(auth.totpEnabled());

    QCOMPARE(auth.signIn(kPassword, QString(), now + 60), SignInResult::TotpRequired);
    QCOMPARE(auth.signIn(kPassword, QStringLiteral("123456"), now + 60), SignInResult::WrongTotp);
    const QString code2 = Totp::formatCode(Totp::code(secret, now + 60));
    QCOMPARE(auth.signIn(kPassword, code2, now + 60), SignInResult::Ok);
    // Same code again within its window: replay rejected.
    QCOMPARE(auth.signIn(kPassword, code2, now + 60), SignInResult::WrongTotp);

    QVERIFY(auth.disableTotp(kPassword, &err));
    QVERIFY(!auth.totpEnabled());
    QCOMPARE(auth.signIn(kPassword, QString(), now + 120), SignInResult::Ok);
  }
};

QTEST_GUILESS_MAIN(TstAuth)
#include "tst_auth.moc"
