#include "platform/SongsSecretStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#if defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#include <qt_windows.h>
#include <wincrypt.h>
#endif

namespace {

constexpr auto kService = "Frankie's Karaoke Studio Songs";

void setError(QString* error, const QString& text)
{
    if (error)
        *error = text;
}

#if defined(Q_OS_MACOS)

template <typename T>
struct Owned {
    T value = nullptr;
    explicit Owned(T v) : value(v) {}
    ~Owned() { if (value) CFRelease(value); }
};

Owned<CFStringRef> stringRef(const QString& value)
{
    return Owned<CFStringRef>(CFStringCreateWithCharacters(
        nullptr, reinterpret_cast<const UniChar*>(value.utf16()), value.size()));
}

Owned<CFDataRef> dataRef(const QByteArray& value)
{
    return Owned<CFDataRef>(CFDataCreate(
        nullptr, reinterpret_cast<const UInt8*>(value.constData()), value.size()));
}

#elif defined(Q_OS_WIN)

QString secretPath(const QString& folder, const QString& name)
{
    const QByteArray safe = name.toUtf8().toBase64(QByteArray::Base64UrlEncoding
                                                    | QByteArray::OmitTrailingEquals);
    return QDir(folder).filePath(QStringLiteral("song-secrets/%1.dpapi").arg(QString::fromLatin1(safe)));
}

#endif

} // namespace

PlatformSongsSecretStore::PlatformSongsSecretStore(QString dataFolder)
    : m_dataFolder(std::move(dataFolder))
{
}

bool PlatformSongsSecretStore::save(const QString& name, const QByteArray& secret, QString* error)
{
#if defined(Q_OS_MACOS)
    const auto service = stringRef(QString::fromLatin1(kService));
    const auto account = stringRef(name);
    const auto data = dataRef(secret);
    const void* matchKeys[] = {kSecClass, kSecAttrService, kSecAttrAccount};
    const void* matchValues[] = {kSecClassGenericPassword, service.value, account.value};
    Owned<CFDictionaryRef> match(CFDictionaryCreate(nullptr, matchKeys, matchValues, 3,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks));
    const void* updateKeys[] = {kSecValueData};
    const void* updateValues[] = {data.value};
    Owned<CFDictionaryRef> update(CFDictionaryCreate(nullptr, updateKeys, updateValues, 1,
                                                     &kCFTypeDictionaryKeyCallBacks,
                                                     &kCFTypeDictionaryValueCallBacks));
    OSStatus status = SecItemUpdate(match.value, update.value);
    if (status == errSecItemNotFound) {
        const void* addKeys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecValueData};
        const void* addValues[] = {kSecClassGenericPassword, service.value, account.value, data.value};
        Owned<CFDictionaryRef> add(CFDictionaryCreate(nullptr, addKeys, addValues, 4,
                                                      &kCFTypeDictionaryKeyCallBacks,
                                                      &kCFTypeDictionaryValueCallBacks));
        status = SecItemAdd(add.value, nullptr);
    }
    if (status != errSecSuccess) {
        setError(error, QStringLiteral("the song secret could not be saved in Keychain (%1)").arg(status));
        return false;
    }
    return true;
#elif defined(Q_OS_WIN)
    DATA_BLOB input{DWORD(secret.size()), reinterpret_cast<BYTE*>(const_cast<char*>(secret.constData()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"Frankie's Karaoke Studio Songs", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        setError(error, QStringLiteral("the song secret could not be protected (%1)").arg(GetLastError()));
        return false;
    }
    const QByteArray protectedBytes(reinterpret_cast<const char*>(output.pbData), int(output.cbData));
    LocalFree(output.pbData);
    const QString path = secretPath(m_dataFolder, name);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        setError(error, QStringLiteral("the song secret folder could not be made"));
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(protectedBytes) != protectedBytes.size()
        || !file.commit()) {
        setError(error, QStringLiteral("the protected song secret could not be saved"));
        return false;
    }
    return true;
#else
    Q_UNUSED(name)
    Q_UNUSED(secret)
    setError(error, QStringLiteral("secure song-secret storage is not available on this platform"));
    return false;
#endif
}

QByteArray PlatformSongsSecretStore::load(const QString& name, QString* error)
{
#if defined(Q_OS_MACOS)
    const auto service = stringRef(QString::fromLatin1(kService));
    const auto account = stringRef(name);
    const void* keys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecReturnData,
                          kSecMatchLimit};
    const void* values[] = {kSecClassGenericPassword, service.value, account.value,
                            kCFBooleanTrue, kSecMatchLimitOne};
    Owned<CFDictionaryRef> query(CFDictionaryCreate(nullptr, keys, values, 5,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks));
    CFTypeRef found = nullptr;
    const OSStatus status = SecItemCopyMatching(query.value, &found);
    Owned<CFTypeRef> result(found);
    if (status == errSecItemNotFound)
        return {};
    if (status != errSecSuccess || !result.value || CFGetTypeID(result.value) != CFDataGetTypeID()) {
        setError(error, QStringLiteral("the song secret could not be read from Keychain (%1)").arg(status));
        return {};
    }
    const auto data = static_cast<CFDataRef>(result.value);
    return QByteArray(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), CFDataGetLength(data));
#elif defined(Q_OS_WIN)
    QFile file(secretPath(m_dataFolder, name));
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, QStringLiteral("the protected song secret could not be read"));
        return {};
    }
    QByteArray protectedBytes = file.readAll();
    DATA_BLOB input{DWORD(protectedBytes.size()), reinterpret_cast<BYTE*>(protectedBytes.data())};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        setError(error, QStringLiteral("the song secret could not be unlocked (%1)").arg(GetLastError()));
        return {};
    }
    const QByteArray clear(reinterpret_cast<const char*>(output.pbData), int(output.cbData));
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return clear;
#else
    Q_UNUSED(name)
    setError(error, QStringLiteral("secure song-secret storage is not available on this platform"));
    return {};
#endif
}

bool PlatformSongsSecretStore::remove(const QString& name, QString* error)
{
#if defined(Q_OS_MACOS)
    const auto service = stringRef(QString::fromLatin1(kService));
    const auto account = stringRef(name);
    const void* keys[] = {kSecClass, kSecAttrService, kSecAttrAccount};
    const void* values[] = {kSecClassGenericPassword, service.value, account.value};
    Owned<CFDictionaryRef> query(CFDictionaryCreate(nullptr, keys, values, 3,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks));
    const OSStatus status = SecItemDelete(query.value);
    if (status != errSecSuccess && status != errSecItemNotFound) {
        setError(error, QStringLiteral("the song secret could not be removed from Keychain (%1)").arg(status));
        return false;
    }
    return true;
#elif defined(Q_OS_WIN)
    const QString path = secretPath(m_dataFolder, name);
    if (!QFile::exists(path) || QFile::remove(path))
        return true;
    setError(error, QStringLiteral("the protected song secret could not be removed"));
    return false;
#else
    Q_UNUSED(name)
    setError(error, QStringLiteral("secure song-secret storage is not available on this platform"));
    return false;
#endif
}
