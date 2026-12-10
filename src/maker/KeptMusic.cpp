#include "maker/KeptMusic.h"

#include "maker/KaraokeExport.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>

namespace maker {

namespace {

const QString kMusic = QStringLiteral("instrumental.mp3");
const QString kLevel = QStringLiteral("level.json");
const QString kKept = QStringLiteral("kept.json");

// "" is the First Way (as the projects write it).
QString wayName(const QString& method)
{
    return method.isEmpty() ? QStringLiteral("difference") : method;
}

bool safeWay(const QString& way)
{
    if (way.isEmpty() || way.size() > 40)
        return false;
    for (const QChar c : way)
        if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != QLatin1Char('-') && c != QLatin1Char('_'))
            return false;
    return true;
}

QString recordingFolder(const QString& dataFolder, const QByteArray& recordingSha256)
{
    if (dataFolder.isEmpty() || recordingSha256.size() != 32)
        return {};
    return QDir(keptMusicRoot(dataFolder)).filePath(QString::fromLatin1(recordingSha256.toHex()));
}

QString wayFolder(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method)
{
    const QString recording = recordingFolder(dataFolder, recordingSha256);
    const QString way = wayName(method);
    if (recording.isEmpty() || !safeWay(way))
        return {};
    return QDir(recording).filePath(way);
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

} // namespace

QString keptMusicRoot(const QString& dataFolder)
{
    return QDir(dataFolder).filePath(QStringLiteral("maker/kept-music"));
}

bool keepMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method,
               const QString& musicMp3, const SoundLevel& level, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const QString folder = wayFolder(dataFolder, recordingSha256, method);
    if (folder.isEmpty())
        return fail(QStringLiteral("the recording is not known"));
    const QByteArray audio = mp3Audio(readFile(musicMp3));
    if (audio.isEmpty())
        return fail(QStringLiteral("the music is missing"));
    // Written beside it first, then put in its place.
    const QString parent = QFileInfo(folder).absolutePath();
    const QString staging = QDir(parent).filePath(
        QStringLiteral(".keeping-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (!QDir().mkpath(staging))
        return fail(QStringLiteral("there is no room to keep the music"));
    QJsonObject kept;
    kept.insert(QStringLiteral("method"), wayName(method));
    kept.insert(QStringLiteral("recording"), QString::fromLatin1(recordingSha256.toHex()));
    kept.insert(QStringLiteral("music"),
                QString::fromLatin1(QCryptographicHash::hash(audio, QCryptographicHash::Sha256).toHex()));
    if (!writeFile(QDir(staging).filePath(kMusic), audio) || !writeLevelFile(level, QDir(staging).filePath(kLevel))
        || !writeFile(QDir(staging).filePath(kKept), QJsonDocument(kept).toJson())) {
        QDir(staging).removeRecursively();
        return fail(QStringLiteral("there is no room to keep the music"));
    }
    // What was kept for that way is moved aside (not removed) until the new
    // one is in its place, and put back if it cannot be.
    QString aside;
    if (QFileInfo::exists(folder)) {
        aside = QDir(parent).filePath(
            QStringLiteral(".replaced-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
        if (!QDir().rename(folder, aside)) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("the music kept before is in use; it was kept as it was"));
        }
    }
    if (!QDir().rename(staging, folder)) {
        QDir(staging).removeRecursively();
        if (!aside.isEmpty())
            QDir().rename(aside, folder);
        return fail(QStringLiteral("the music could not be kept"));
    }
    if (!aside.isEmpty())
        QDir(aside).removeRecursively();
    return true;
}

QString keptMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method)
{
    const QString folder = wayFolder(dataFolder, recordingSha256, method);
    if (folder.isEmpty())
        return {};
    const QJsonObject kept = QJsonDocument::fromJson(readFile(QDir(folder).filePath(kKept))).object();
    const QString music = QDir(folder).filePath(kMusic);
    if (kept.value(QStringLiteral("method")).toString() != wayName(method)
        || kept.value(QStringLiteral("recording")).toString() != QString::fromLatin1(recordingSha256.toHex())
        || !QFileInfo(QDir(folder).filePath(kLevel)).isFile())
        return {};
    const QByteArray audio = readFile(music);
    if (audio.isEmpty()
        || kept.value(QStringLiteral("music")).toString()
               != QString::fromLatin1(QCryptographicHash::hash(audio, QCryptographicHash::Sha256).toHex()))
        return {};
    return music;
}

QStringList keptMethods(const QString& dataFolder, const QByteArray& recordingSha256)
{
    const QString recording = recordingFolder(dataFolder, recordingSha256);
    if (recording.isEmpty())
        return {};
    QStringList ways;
    for (const QString& way : QDir(recording).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString method = way == QLatin1String("difference") ? QString() : way;
        if (!way.startsWith(QLatin1Char('.')) && !keptMusic(dataFolder, recordingSha256, method).isEmpty())
            ways << method;
    }
    return ways;
}

void forgetKeptMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method)
{
    const QString folder = wayFolder(dataFolder, recordingSha256, method);
    if (folder.isEmpty())
        return;
    QDir(folder).removeRecursively();
    // The recording's folder goes once nothing is kept for it.
    QDir recording(QFileInfo(folder).absolutePath());
    if (recording.exists() && recording.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden))
        QDir().rmdir(recording.path());
}

} // namespace maker
