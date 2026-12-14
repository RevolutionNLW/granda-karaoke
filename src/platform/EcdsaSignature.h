#pragma once

#include <QByteArray>

// ECDSA on the NIST P-256 curve with SHA-256, using the operating system's
// own cryptography (Windows CNG, the macOS Security framework): how update
// manifests are signed (`openssl dgst -sha256 -sign`) and checked.
namespace ecdsa {

// publicKey: the uncompressed point, 65 bytes (0x04, X, Y).
// signature: DER, as OpenSSL writes it (SEQUENCE of INTEGER r, INTEGER s).
// False for any malformed key or signature, and for a wrong one.
bool verifyP256Sha256(const QByteArray& publicKey, const QByteArray& message,
                      const QByteArray& signature);

// Splits a DER signature into r and s, 32 bytes each (big-endian). False
// unless it is a well-formed DER signature with r and s in range.
bool derToRaw(const QByteArray& der, QByteArray* raw64);
// The reverse (minimal DER).
QByteArray rawToDer(const QByteArray& raw64);

// Signs with a private key, 32 bytes (D), and its matching public key.
// Empty on failure. Song-index signing uses this on the owner's Mac.
QByteArray signP256Sha256(const QByteArray& privateKey, const QByteArray& publicKey,
                          const QByteArray& message);

// Creates a P-256 signing key with the operating system crypto provider.
// The private value must immediately be put in secure platform storage.
// Implemented on macOS, where song publishing is supported.
bool generateP256KeyPair(QByteArray* privateKey, QByteArray* publicKey);

// Compatibility name retained for existing tests.
QByteArray signP256Sha256ForTesting(const QByteArray& privateKey, const QByteArray& publicKey,
                                    const QByteArray& message);

} // namespace ecdsa
