#include "platform/EcdsaSignature.h"

#include <QCryptographicHash>

#if defined(Q_OS_WIN)
#include <qt_windows.h>
#include <bcrypt.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

namespace ecdsa {

namespace {

constexpr int kPart = 32;  // bytes in r, s, X, Y and D on P-256

// A DER INTEGER at `pos` holding a positive number of at most 32 bytes.
bool readInteger(const QByteArray& der, int& pos, QByteArray* value)
{
    if (pos + 2 > der.size() || static_cast<unsigned char>(der[pos]) != 0x02)
        return false;
    const int length = static_cast<unsigned char>(der[pos + 1]);
    pos += 2;
    if (length < 1 || length > kPart + 1 || pos + length > der.size())
        return false;
    QByteArray bytes = der.mid(pos, length);
    pos += length;
    if (static_cast<unsigned char>(bytes[0]) & 0x80)
        return false;  // negative
    if (bytes.size() > 1 && bytes[0] == 0 && !(static_cast<unsigned char>(bytes[1]) & 0x80))
        return false;  // not minimal
    if (bytes.size() == kPart + 1) {
        if (bytes[0] != 0)
            return false;
        bytes.remove(0, 1);
    }
    if (bytes.count('\0') == bytes.size())
        return false;  // zero
    *value = QByteArray(kPart - bytes.size(), '\0') + bytes;
    return true;
}

QByteArray derInteger(QByteArray value)
{
    while (value.size() > 1 && value[0] == 0 && !(static_cast<unsigned char>(value[1]) & 0x80))
        value.remove(0, 1);
    if (static_cast<unsigned char>(value[0]) & 0x80)
        value.prepend('\0');
    return QByteArray(1, '\x02') + QByteArray(1, char(value.size())) + value;
}

} // namespace

bool derToRaw(const QByteArray& der, QByteArray* raw64)
{
    if (der.size() < 8 || der.size() > 72 || static_cast<unsigned char>(der[0]) != 0x30)
        return false;
    if (static_cast<unsigned char>(der[1]) != der.size() - 2)
        return false;  // short-form length covering exactly the rest
    int pos = 2;
    QByteArray r;
    QByteArray s;
    if (!readInteger(der, pos, &r) || !readInteger(der, pos, &s) || pos != der.size())
        return false;
    *raw64 = r + s;
    return true;
}

QByteArray rawToDer(const QByteArray& raw64)
{
    if (raw64.size() != 2 * kPart)
        return {};
    const QByteArray body = derInteger(raw64.left(kPart)) + derInteger(raw64.mid(kPart));
    return QByteArray(1, '\x30') + QByteArray(1, char(body.size())) + body;
}

#if defined(Q_OS_WIN)

namespace {

struct Algorithm {
    BCRYPT_ALG_HANDLE handle = nullptr;
    explicit Algorithm(LPCWSTR name) { BCryptOpenAlgorithmProvider(&handle, name, nullptr, 0); }
    ~Algorithm()
    {
        if (handle)
            BCryptCloseAlgorithmProvider(handle, 0);
    }
};

struct Key {
    BCRYPT_KEY_HANDLE handle = nullptr;
    ~Key()
    {
        if (handle)
            BCryptDestroyKey(handle);
    }
};

bool importKey(Algorithm& algorithm, Key& key, const QByteArray& publicKey, const QByteArray& privateKey)
{
    if (!algorithm.handle || publicKey.size() != 1 + 2 * kPart || publicKey[0] != 0x04)
        return false;
    const bool isPrivate = !privateKey.isEmpty();
    BCRYPT_ECCKEY_BLOB header;
    header.dwMagic = isPrivate ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    header.cbKey = kPart;
    QByteArray blob(reinterpret_cast<const char*>(&header), sizeof header);
    blob += publicKey.mid(1);
    if (isPrivate)
        blob += privateKey;
    return BCryptImportKeyPair(algorithm.handle, nullptr,
                               isPrivate ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB, &key.handle,
                               reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0)
        == 0;
}

} // namespace

bool verifyP256Sha256(const QByteArray& publicKey, const QByteArray& message, const QByteArray& signature)
{
    QByteArray raw;
    if (!derToRaw(signature, &raw))
        return false;
    Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    if (!importKey(algorithm, key, publicKey, {}))
        return false;
    QByteArray hash = QCryptographicHash::hash(message, QCryptographicHash::Sha256);
    return BCryptVerifySignature(key.handle, nullptr, reinterpret_cast<PUCHAR>(hash.data()), ULONG(hash.size()),
                                 reinterpret_cast<PUCHAR>(raw.data()), ULONG(raw.size()), 0)
        == 0;
}

QByteArray signP256Sha256(const QByteArray& privateKey, const QByteArray& publicKey,
                          const QByteArray& message)
{
    Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    Key key;
    if (privateKey.size() != kPart || !importKey(algorithm, key, publicKey, privateKey))
        return {};
    QByteArray hash = QCryptographicHash::hash(message, QCryptographicHash::Sha256);
    QByteArray raw(2 * kPart, '\0');
    ULONG written = 0;
    if (BCryptSignHash(key.handle, nullptr, reinterpret_cast<PUCHAR>(hash.data()), ULONG(hash.size()),
                       reinterpret_cast<PUCHAR>(raw.data()), ULONG(raw.size()), &written, 0)
            != 0
        || written != ULONG(raw.size()))
        return {};
    return rawToDer(raw);
}

bool generateP256KeyPair(QByteArray*, QByteArray*)
{
    return false; // the owner creates signing keys on macOS
}

#elif defined(Q_OS_MACOS)

namespace {

template <typename T>
struct Owned {
    T ref = nullptr;
    explicit Owned(T value) : ref(value) {}
    ~Owned()
    {
        if (ref)
            CFRelease(ref);
    }
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
};

SecKeyRef createKey(const QByteArray& bytes, bool isPrivate)
{
    Owned<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(bytes.constData()), bytes.size()));
    const void* keys[] = {kSecAttrKeyType, kSecAttrKeyClass};
    const void* values[] = {kSecAttrKeyTypeECSECPrimeRandom,
                            isPrivate ? kSecAttrKeyClassPrivate : kSecAttrKeyClassPublic};
    Owned<CFDictionaryRef> attributes(CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks));
    if (!data.ref || !attributes.ref)
        return nullptr;
    return SecKeyCreateWithData(data.ref, attributes.ref, nullptr);
}

} // namespace

bool verifyP256Sha256(const QByteArray& publicKey, const QByteArray& message, const QByteArray& signature)
{
    QByteArray raw;
    if (publicKey.size() != 1 + 2 * kPart || publicKey[0] != 0x04 || !derToRaw(signature, &raw))
        return false;
    Owned<SecKeyRef> key(createKey(publicKey, false));
    if (!key.ref)
        return false;
    // The checked DER, re-encoded minimally, is what is verified.
    const QByteArray der = rawToDer(raw);
    Owned<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(message.constData()), message.size()));
    Owned<CFDataRef> sig(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(der.constData()), der.size()));
    if (!data.ref || !sig.ref)
        return false;
    return SecKeyVerifySignature(key.ref, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, data.ref, sig.ref,
                                 nullptr);
}

QByteArray signP256Sha256(const QByteArray& privateKey, const QByteArray& publicKey,
                          const QByteArray& message)
{
    if (privateKey.size() != kPart || publicKey.size() != 1 + 2 * kPart)
        return {};
    Owned<SecKeyRef> key(createKey(publicKey + privateKey, true));
    if (!key.ref)
        return {};
    Owned<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(message.constData()), message.size()));
    Owned<CFDataRef> sig(SecKeyCreateSignature(key.ref, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, data.ref,
                                               nullptr));
    if (!sig.ref)
        return {};
    return QByteArray(reinterpret_cast<const char*>(CFDataGetBytePtr(sig.ref)), CFDataGetLength(sig.ref));
}

bool generateP256KeyPair(QByteArray* privateKey, QByteArray* publicKey)
{
    if (!privateKey || !publicKey)
        return false;
    const void* keys[] = {kSecAttrKeyType, kSecAttrKeySizeInBits};
    const int bits = 256;
    Owned<CFNumberRef> size(CFNumberCreate(nullptr, kCFNumberIntType, &bits));
    const void* values[] = {kSecAttrKeyTypeECSECPrimeRandom, size.ref};
    Owned<CFDictionaryRef> attributes(CFDictionaryCreate(nullptr, keys, values, 2,
                                                         &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks));
    if (!size.ref || !attributes.ref)
        return false;
    Owned<SecKeyRef> key(SecKeyCreateRandomKey(attributes.ref, nullptr));
    Owned<SecKeyRef> pub(key.ref ? SecKeyCopyPublicKey(key.ref) : nullptr);
    Owned<CFDataRef> privData(key.ref ? SecKeyCopyExternalRepresentation(key.ref, nullptr) : nullptr);
    Owned<CFDataRef> pubData(pub.ref ? SecKeyCopyExternalRepresentation(pub.ref, nullptr) : nullptr);
    if (!privData.ref || !pubData.ref)
        return false;
    const QByteArray priv(reinterpret_cast<const char*>(CFDataGetBytePtr(privData.ref)),
                          CFDataGetLength(privData.ref));
    const QByteArray point(reinterpret_cast<const char*>(CFDataGetBytePtr(pubData.ref)),
                           CFDataGetLength(pubData.ref));
    if (priv.size() != 97 || point.size() != 65 || priv.left(65) != point)
        return false;
    *privateKey = priv.mid(65);
    *publicKey = point;
    return true;
}

#else

bool verifyP256Sha256(const QByteArray&, const QByteArray&, const QByteArray&)
{
    return false;  // no update signatures on other systems
}

QByteArray signP256Sha256(const QByteArray&, const QByteArray&, const QByteArray&)
{
    return {};
}

bool generateP256KeyPair(QByteArray*, QByteArray*)
{
    return false;
}

#endif

QByteArray signP256Sha256ForTesting(const QByteArray& privateKey, const QByteArray& publicKey,
                                    const QByteArray& message)
{
    return signP256Sha256(privateKey, publicKey, message);
}

} // namespace ecdsa
