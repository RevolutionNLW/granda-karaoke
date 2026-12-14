#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>

class ISongsSecretStore {
public:
    virtual ~ISongsSecretStore() = default;
    virtual bool save(const QString& name, const QByteArray& secret, QString* error = nullptr) = 0;
    virtual QByteArray load(const QString& name, QString* error = nullptr) = 0;
    virtual bool remove(const QString& name, QString* error = nullptr) = 0;
};

class MemorySongsSecretStore final : public ISongsSecretStore {
public:
    bool save(const QString& name, const QByteArray& secret, QString*) override
    {
        m_values.insert(name, secret);
        return true;
    }
    QByteArray load(const QString& name, QString*) override { return m_values.value(name); }
    bool remove(const QString& name, QString*) override
    {
        m_values.remove(name);
        return true;
    }

private:
    QHash<QString, QByteArray> m_values;
};

// Keychain on macOS, a DPAPI-protected file on Windows. The fallback refuses
// to store secrets rather than writing them in plain text.
class PlatformSongsSecretStore final : public ISongsSecretStore {
public:
    explicit PlatformSongsSecretStore(QString dataFolder);
    bool save(const QString& name, const QByteArray& secret, QString* error = nullptr) override;
    QByteArray load(const QString& name, QString* error = nullptr) override;
    bool remove(const QString& name, QString* error = nullptr) override;

private:
    QString m_dataFolder;
};
