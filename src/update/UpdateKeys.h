#pragma once

#include <QByteArray>
#include <QList>

// The public halves of the keys that sign release update manifests (ECDSA
// P-256, uncompressed point as hex: "04" + X + Y). Only manifests signed by
// one of these are believed. Keep more than one only while moving to a new
// key. The private keys are never in this repository.
//
// EMPTY until the owner creates the release key (see
// docs/design/v0.1.3-installer-updater.md): a build without a key offers no
// updates at all.
namespace update {

inline QList<QByteArray> releaseKeys()
{
    const char* const keys[] = {
        nullptr,
    };
    QList<QByteArray> result;
    for (const char* key : keys) {
        if (key)
            result.append(QByteArray::fromHex(key));
    }
    return result;
}

} // namespace update
