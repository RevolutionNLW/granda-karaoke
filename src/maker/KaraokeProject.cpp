#include "maker/KaraokeProject.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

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

QJsonObject timingToJson(const TimingMap& t)
{
    QJsonArray anchors;
    for (const BeatAnchor& a : t.anchors) {
        QJsonObject o{{QStringLiteral("beat"), a.beat}, {QStringLiteral("ms"), a.ms}};
        if (a.manual)
            o.insert(QStringLiteral("manual"), true);
        anchors.append(o);
    }
    return QJsonObject{{QStringLiteral("meter"), t.meter.text()},
                       {QStringLiteral("downbeat"), t.downbeat},
                       {QStringLiteral("anchors"), anchors},
                       {QStringLiteral("confidence"), t.confidence},
                       {QStringLiteral("meterConfidence"), t.meterConfidence},
                       {QStringLiteral("tempoManual"), t.tempoManual},
                       {QStringLiteral("meterManual"), t.meterManual}};
}

// A damaged grid is dropped (the beat can be found or tapped again), never
// the whole project.
TimingMap timingFromJson(const QJsonObject& o)
{
    TimingMap t;
    t.meter = Meter::fromText(o.value(QStringLiteral("meter")).toString()).value_or(Meter{});
    t.downbeat = o.value(QStringLiteral("downbeat")).toInt(0);
    t.confidence = std::clamp(o.value(QStringLiteral("confidence")).toDouble(0), 0.0, 1.0);
    t.meterConfidence = std::clamp(o.value(QStringLiteral("meterConfidence")).toDouble(0), 0.0, 1.0);
    t.tempoManual = o.value(QStringLiteral("tempoManual")).toBool(false);
    t.meterManual = o.value(QStringLiteral("meterManual")).toBool(false);
    const QJsonArray anchors = o.value(QStringLiteral("anchors")).toArray();
    for (const QJsonValue v : anchors) {
        const QJsonObject a = v.toObject();
        const qint64 beat = timeFrom(a.value(QStringLiteral("beat")));
        const qint64 ms = timeFrom(a.value(QStringLiteral("ms")));
        if (beat < 0 || beat > 1000000 || ms < 0 || anchors.size() > 100000
            || (!t.anchors.isEmpty() && (beat <= t.anchors.last().beat || ms <= t.anchors.last().ms))) {
            t.anchors.clear();
            break;
        }
        t.anchors.append(BeatAnchor{int(beat), ms, a.value(QStringLiteral("manual")).toBool(false)});
    }
    if (t.anchors.size() < 2)
        t.anchors.clear();
    for (int i = 1; i < t.anchors.size(); ++i) {
        const double bpm = 60000.0 * (t.anchors[i].beat - t.anchors[i - 1].beat) / double(t.anchors[i].ms - t.anchors[i - 1].ms);
        if (bpm < kMinBpm || bpm > kMaxBpm) {
            t.anchors.clear();
            break;
        }
    }
    return t;
}

} // namespace

void updateAutomaticTiming(KaraokeProject& project)
{
    project.countIns = automaticCountIns(project.lyrics, project.timing, project.countIns);
    project.sections = automaticSections(project.lyrics, project.sections);
}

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
    QJsonArray countIns;
    for (const CountIn& c : project.countIns)
        countIns.append(QJsonObject{{QStringLiteral("entranceMs"), c.entranceMs},
                                    {QStringLiteral("dots"), c.dots},
                                    {QStringLiteral("manual"), c.manual},
                                    {QStringLiteral("enabled"), c.enabled}});
    QJsonArray sections;
    for (const SongSection& s : project.sections)
        sections.append(QJsonObject{{QStringLiteral("kind"), s.kind},
                                    {QStringLiteral("label"), s.label},
                                    {QStringLiteral("startMs"), s.startMs},
                                    {QStringLiteral("endMs"), s.endMs},
                                    {QStringLiteral("manual"), s.manual}});
    QJsonArray voice;
    for (const auto& [from, to] : project.voiceHeard)
        voice.append(QJsonArray{from, to});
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
        {QStringLiteral("timing"), timingToJson(project.timing)},
        {QStringLiteral("countIns"), countIns},
        {QStringLiteral("sections"), sections},
        {QStringLiteral("voiceHeard"), voice},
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
    // Musical timing (format 2; none in format 1 projects).
    p.timing = timingFromJson(root.value(QStringLiteral("timing")).toObject());
    for (const QJsonValue v : root.value(QStringLiteral("countIns")).toArray()) {
        const QJsonObject o = v.toObject();
        const qint64 entrance = timeFrom(o.value(QStringLiteral("entranceMs")));
        if (entrance < 0)
            continue;
        p.countIns.append(CountIn{entrance, std::clamp(o.value(QStringLiteral("dots")).toInt(0), 0, kMaxCountInDots),
                                  o.value(QStringLiteral("manual")).toBool(false),
                                  o.value(QStringLiteral("enabled")).toBool(true)});
    }
    for (const QJsonValue v : root.value(QStringLiteral("sections")).toArray()) {
        const QJsonObject o = v.toObject();
        const qint64 start = timeFrom(o.value(QStringLiteral("startMs")));
        const qint64 end = timeFrom(o.value(QStringLiteral("endMs")));
        if (start < 0 || end <= start)
            continue;
        p.sections.append(SongSection{o.value(QStringLiteral("kind")).toString().left(40),
                                      o.value(QStringLiteral("label")).toString().left(100), start, end,
                                      o.value(QStringLiteral("manual")).toBool(false)});
    }
    for (const QJsonValue v : root.value(QStringLiteral("voiceHeard")).toArray()) {
        const QJsonArray span = v.toArray();
        const qint64 from = timeFrom(span.at(0)), to = timeFrom(span.at(1));
        if (from >= 0 && to > from)
            p.voiceHeard.append({from, to});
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
