#include "Update.hpp"
#include "update_signing_key.hpp"

namespace zledger {
namespace {

QString &testKey() {
  static QString key;
  return key;
}

bool &testKeySet() {
  static bool set = false;
  return set;
}

} // namespace

QString updateSigningPublicKey() {
  if (testKeySet())
    return testKey();
  return QString::fromLatin1(kUpdateSigningPublicKey);
}

void setUpdateSigningPublicKeyForTests(const QString &base64) {
  testKeySet() = true;
  testKey() = base64;
}

} // namespace zledger
