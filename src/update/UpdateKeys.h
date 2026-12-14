#pragma once

#include <QByteArray>
#include <QList>

// The public halves of the keys that sign release update manifests (ECDSA
// P-256, uncompressed point as hex: "04" + X + Y). Only manifests signed by
// one of these are believed. Keep more than one only while moving to a new
// key. The private keys are never in this repository.
//
// Created 2026-12-14 with packaging/update/release-key.sh: the PRIMARY key
// (encrypted on the owner's Mac, signs normal releases) and the BACKUP key
// (encrypted and kept offline, for when the primary is lost). Never remove
// a key that installed copies still need; see docs/releasing-updates.md.
namespace update {

inline QList<QByteArray> releaseKeys()
{
    const char* const keys[] = {
        // PRIMARY
        "0427a7b2ad36760d787d360716e12bc560b518daa1080e6bc9545814ddd9e57f2986c744eaae0c21a95dbe4786a7cac20d2c60ba22f3ad4861b3d7a508737a8886",
        // BACKUP (private half offline)
        "042d05d7358da0ac69069cd207d97fab9c6bdc8b15c84fc77ce9d3816b8f833ed8dfa8124745910322168a8ca6203d28c637e35ed9f03d8fa61b26c00254fa721d",
    };
    QList<QByteArray> result;
    for (const char* key : keys) {
        if (key)
            result.append(QByteArray::fromHex(key));
    }
    return result;
}

} // namespace update
