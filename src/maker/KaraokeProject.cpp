#include "maker/KaraokeProject.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace maker {

namespace {

constexpr auto kProduct = "FrankiesKaraokeStudio.SongMakerProject";

QJsonValue time(qint64 ms)
{
    return ms < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(ms);
}

qint64 timeFrom(const QJsonValue& value)
{
    return value.isDouble() ? value.toInteger(-1) : -1;
}

} // namespace

QByteArray projectToJson(const KaraokeProject& project)
{
    QJsonArray lines;
    for (const LyricLine& line : project.lyrics.lines) {
        QJsonArray words;
        for (const TimedWord& word : line.words)
            words.append(QJsonObject{{QStringLiteral("text"), word.text},
                                     {QStringLiteral("start"), time(word.startMs)},
                                     {QStringLiteral("end"), time(word.endMs)}});
        lines.append(QJsonObject{{QStringLiteral("start"), time(line.startMs)},
                                 {QStringLiteral("end"), time(line.endMs)},
                                 {QStringLiteral("words"), words}});
    }
    const QJsonObject root{
        {QStringLiteral("product"), QLatin1String(kProduct)},
        {QStringLiteral("format"), KaraokeProject::kFormat},
        {QStringLiteral("title"), project.lyrics.title},
        {QStringLiteral("artist"), project.lyrics.artist},
        {QStringLiteral("durationMs"), project.lyrics.durationMs},
        {QStringLiteral("source"), QJsonObject{{QStringLiteral("path"), project.sourcePath},
                                               {QStringLiteral("size"), project.sourceSize},
                                               {QStringLiteral("sha256"), QString::fromLatin1(project.sourceSha256.toHex())}}},
        {QStringLiteral("instrumentalFile"), project.instrumentalFile},
        {QStringLiteral("lyricsFile"), project.lyricsFile},
        {QStringLiteral("separationModel"), project.separationModel},
        {QStringLiteral("transcriptionModel"), project.transcriptionModel},
        {QStringLiteral("uncertainLines"), QJsonArray::fromStringList(project.uncertainLines)},
        {QStringLiteral("created"), project.created.toUTC().toString(Qt::ISODate)},
        {QStringLiteral("modified"), project.modified.toUTC().toString(Qt::ISODate)},
        {QStringLiteral("lines"), lines},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool projectFromJson(const QByteArray& json, KaraokeProject* project, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("the song's project file is damaged"));
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("product")).toString() != QLatin1String(kProduct))
        return fail(QStringLiteral("this is not a Song Maker project"));
    const int format = root.value(QStringLiteral("format")).toInt(0);
    if (format < 1)
        return fail(QStringLiteral("the song's project file is damaged"));
    if (format > KaraokeProject::kFormat)
        return fail(QStringLiteral("this song was made by a newer version of the program"));
    KaraokeProject p;
    p.lyrics.title = root.value(QStringLiteral("title")).toString();
    p.lyrics.artist = root.value(QStringLiteral("artist")).toString();
    p.lyrics.durationMs = root.value(QStringLiteral("durationMs")).toInteger(0);
    const QJsonObject source = root.value(QStringLiteral("source")).toObject();
    p.sourcePath = source.value(QStringLiteral("path")).toString();
    p.sourceSize = source.value(QStringLiteral("size")).toInteger(0);
    p.sourceSha256 = QByteArray::fromHex(source.value(QStringLiteral("sha256")).toString().toLatin1());
    p.instrumentalFile = root.value(QStringLiteral("instrumentalFile")).toString();
    p.lyricsFile = root.value(QStringLiteral("lyricsFile")).toString();
    p.separationModel = root.value(QStringLiteral("separationModel")).toString();
    p.transcriptionModel = root.value(QStringLiteral("transcriptionModel")).toString();
    for (const QJsonValue v : root.value(QStringLiteral("uncertainLines")).toArray())
        p.uncertainLines.append(v.toString());
    p.created = QDateTime::fromString(root.value(QStringLiteral("created")).toString(), Qt::ISODate);
    p.modified = QDateTime::fromString(root.value(QStringLiteral("modified")).toString(), Qt::ISODate);
    for (const QJsonValue lineValue : root.value(QStringLiteral("lines")).toArray()) {
        const QJsonObject lineObject = lineValue.toObject();
        LyricLine line;
        line.startMs = timeFrom(lineObject.value(QStringLiteral("start")));
        line.endMs = timeFrom(lineObject.value(QStringLiteral("end")));
        for (const QJsonValue wordValue : lineObject.value(QStringLiteral("words")).toArray()) {
            const QJsonObject w = wordValue.toObject();
            line.words.append(TimedWord{w.value(QStringLiteral("text")).toString(),
                                        timeFrom(w.value(QStringLiteral("start"))),
                                        timeFrom(w.value(QStringLiteral("end")))});
        }
        if (line.words.isEmpty())
            return fail(QStringLiteral("the song's project file is damaged"));
        p.lyrics.lines.append(line);
    }
    *project = p;
    return true;
}

bool saveProject(const KaraokeProject& project, const QString& path, QString* error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("the song's project could not be saved");
        return false;
    }
    const QByteArray json = projectToJson(project);
    if (file.write(json) != json.size() || !file.commit()) {
        if (error)
            *error = QStringLiteral("the song's project could not be saved");
        return false;
    }
    return true;
}

bool loadProject(const QString& path, KaraokeProject* project, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("the song's project could not be opened");
        return false;
    }
    return projectFromJson(file.readAll(), project, error);
}

} // namespace maker
