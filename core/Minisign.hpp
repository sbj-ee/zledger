#pragma once

#include <QByteArray>
#include <QString>

#include <array>
#include <optional>

namespace zledger {

// Verify minisign detached signatures with libsodium Ed25519.
// Public key: base64("Ed" | key id (8) | public key (32)).
// Signature file:
//   untrusted comment: ...
//   base64("ED" or "Ed" | key id (8) | signature (64))
//   trusted comment: ...
//   base64(global signature (64))
// "ED" signs BLAKE2b-512(file); legacy "Ed" signs the file.
struct MinisignPublicKey {
  std::array<unsigned char, 8> keyId{};
  std::array<unsigned char, 32> key{};

  static std::optional<MinisignPublicKey> parse(const QString &text, QString *error = nullptr);
};

struct MinisignResult {
  bool ok = false;
  QString error;
  QString trustedComment;
};

MinisignResult verifyMinisign(const QByteArray &message, const QByteArray &signatureFile,
                              const MinisignPublicKey &key);

} // namespace zledger
