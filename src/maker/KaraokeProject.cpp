#include "maker/KaraokeProject.h"

#include <QCryptographicHash>
#include "maker/MusicMethods.h"

#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"
#include "music/MusicalKey.h"

#include <QFileInfo>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstdlib>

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

// A time that may be missing (-1), or must be no later than `latest`.
bool timeAllowed(qint64 ms, qint64 latest)
{
    return ms >= -1 && ms <= latest;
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
// the whole project. latestMs: the latest time a beat may have.
TimingMap timingFromJson(const QJsonObject& o, qint64 latestMs)
{
    TimingMap t;
    t.meter = Meter::fromText(o.value(QStringLiteral("meter")).toString()).value_or(Meter{});
    t.downbeat = o.value(QStringLiteral("downbeat")).toInt(0);
    if (std::abs(t.downbeat) > kMaxBeatNumber)
        t.downbeat = 0;
    t.confidence = std::clamp(o.value(QStringLiteral("confidence")).toDouble(0), 0.0, 1.0);
    t.meterConfidence = std::clamp(o.value(QStringLiteral("meterConfidence")).toDouble(0), 0.0, 1.0);
    t.tempoManual = o.value(QStringLiteral("tempoManual")).toBool(false);
    t.meterManual = o.value(QStringLiteral("meterManual")).toBool(false);
    const QJsonArray anchors = o.value(QStringLiteral("anchors")).toArray();
    if (anchors.size() <= kMaxProjectAnchors) {
        for (const QJsonValue v : anchors) {
            const QJsonObject a = v.toObject();
            const qint64 beat = timeFrom(a.value(QStringLiteral("beat")));
            const qint64 ms = timeFrom(a.value(QStringLiteral("ms")));
            if (beat < 0 || beat > kMaxBeatNumber || ms < 0 || ms > latestMs
                || (!t.anchors.isEmpty() && (beat <= t.anchors.last().beat || ms <= t.anchors.last().ms))) {
                t.anchors.clear();
                break;
            }
            t.anchors.append(BeatAnchor{int(beat), ms, a.value(QStringLiteral("manual")).toBool(false)});
        }
    }
    for (int i = 1; i < t.anchors.size(); ++i) {
        const double bpm = 60000.0 * (t.anchors[i].beat - t.anchors[i - 1].beat) / double(t.anchors[i].ms - t.anchors[i - 1].ms);
        if (bpm < kMinBpm || bpm > kMaxBpm) {
            t.anchors.clear();
            break;
        }
    }
    if (t.anchors.size() < 2) {
        // No grid: nothing about it was set by hand (so it can be found again).
        t.anchors.clear();
        t.tempoManual = false;
        t.confidence = 0;
    }
    return t;
}

} // namespace

QString playedMp3File(const KaraokeProject& project)
{
    // The pair shares its name: "<name>.cdg" plays with "<name>.mp3".
    if (project.lyricsFile.isEmpty())
        return project.instrumentalFile;
    return QFileInfo(project.lyricsFile).completeBaseName() + QStringLiteral(".mp3");
}

void updateAutomaticTiming(KaraokeProject& project)
{
    project.countIns = automaticCountIns(project.lyrics, project.timing, project.countIns);
    // Typed labels' parts are made again from the lines every time.
    QList<SongSection> current;
    for (const SongSection& s : std::as_const(project.sections)) {
        if (s.manual || s.kind == QLatin1String("instrumental"))
            current.append(s);
    }
    QList<SongSection> sections = automaticSections(project.lyrics, current);
    const auto& lines = project.lyrics.lines;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].section.isEmpty() || lines[i].startMs < 0)
            continue;
        qint64 end = lines[i].endMs;
        for (int k = i + 1; k < lines.size() && lines[k].section.isEmpty(); ++k)
            end = std::max(end, lines[k].endMs);
        if (end <= lines[i].startMs)
            continue;
        QString kind = lines[i].section.toLower();
        kind = kind.section(QLatin1Char(' '), 0, 0).section(QLatin1Char(':'), 0, 0);
        sections.append(SongSection{kind.left(40), lines[i].section.left(100), lines[i].startMs, end, false});
    }
    std::stable_sort(sections.begin(), sections.end(),
                     [](const SongSection& a, const SongSection& b) { return a.startMs < b.startMs; });
    project.sections = sections;
}

QString originalKeyName(const KaraokeProject& project)
{
    const auto key = music::MusicalKey::fromIndex(project.originalKey);
    return key ? QString::fromStdString(key->name()) : QString();
}

QString songIdentity(const KaraokeProject& project)
{
    if (!project.songId.isEmpty())
        return project.songId;
    if (project.sourceSha256.isEmpty() || !project.created.isValid())
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(project.sourceSha256);
    hash.addData(project.created.toUTC().toString(Qt::ISODate).toUtf8());
    return QString::fromLatin1(hash.result().toHex().left(32));
}

QByteArray projectToJson(const KaraokeProject& project)
{
    QJsonArray lines;
    for (const LyricLine& line : project.lyrics.lines) {
        QJsonArray words;
        for (const TimedWord& word : line.words) {
            QJsonObject w{{QStringLiteral("text"), word.text},
                          {QStringLiteral("start"), time(word.startMs)},
                          {QStringLiteral("end"), time(word.endMs)}};
            if (word.confidence >= 0)
                w.insert(QStringLiteral("confidence"), std::round(word.confidence * 100) / 100);
            words.append(w);
        }
        QJsonObject o{{QStringLiteral("start"), time(line.startMs)},
                      {QStringLiteral("end"), time(line.endMs)},
                      {QStringLiteral("words"), words}};
        if (line.manual)
            o.insert(QStringLiteral("manual"), true);
        if (line.wordsTimedByListening)
            o.insert(QStringLiteral("wordsTimedByListening"), true);
        if (line.wordsSpread)
            o.insert(QStringLiteral("wordsSpread"), true);
        if (!line.section.isEmpty())
            o.insert(QStringLiteral("section"), line.section);
        lines.append(o);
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
    QJsonArray heard;
    for (const HeardWord& h : project.heard)
        heard.append(QJsonArray{h.text, h.startMs, h.endMs, h.probability >= 0 ? std::round(h.probability * 100) / 100 : -1.0});
    QJsonObject root{
        {QStringLiteral("product"), QLatin1String(kProduct)},
        {QStringLiteral("format"), KaraokeProject::kFormat},
        {QStringLiteral("title"), project.lyrics.title},
        {QStringLiteral("artist"), project.lyrics.artist},
        {QStringLiteral("durationMs"), project.lyrics.durationMs},
        {QStringLiteral("source"), QJsonObject{{QStringLiteral("path"), project.sourcePath},
                                               {QStringLiteral("size"), project.sourceSize},
                                               {QStringLiteral("sha256"), QString::fromLatin1(project.sourceSha256.toHex())}}},
        {QStringLiteral("instrumentalFile"), project.instrumentalFile},
        {QStringLiteral("instrumentalMethod"), project.instrumentalMethod},
        {QStringLiteral("fksIntro"), project.fksIntro},
        {QStringLiteral("introMadeFrom"), QString::fromLatin1(project.introMadeFrom.toHex())},
        {QStringLiteral("introMadeMs"), project.introMadeMs},
        {QStringLiteral("voiceFile"), project.voiceFile},
        {QStringLiteral("level"), levelToJson(project.level)},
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
        {QStringLiteral("heard"), heard},
        {QStringLiteral("checked"), QJsonArray::fromStringList(project.checked)},
    };
    if (!project.formerNames.isEmpty())
        root.insert(QStringLiteral("formerNames"), QJsonArray::fromStringList(project.formerNames));
    if (!project.songId.isEmpty())
        root.insert(QStringLiteral("songId"), project.songId);
    if (const auto key = music::MusicalKey::fromIndex(project.originalKey))
        root.insert(QStringLiteral("originalKey"), QString::fromStdString(key->name()));
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool projectFromJson(const QByteArray& json, KaraokeProject* project, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (json.size() > kMaxProjectBytes)
        return fail(QStringLiteral("the song's project file is too large (it may be damaged)"));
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
    if (p.lyrics.durationMs < 0 || p.lyrics.durationMs > kMaxProjectSongMs)
        return fail(QStringLiteral("the song's project file is damaged"));
    const qint64 latest = (p.lyrics.durationMs > 0 ? p.lyrics.durationMs : kMaxProjectSongMs) + kProjectTimeSlackMs;
    const QJsonObject source = root.value(QStringLiteral("source")).toObject();
    p.sourcePath = source.value(QStringLiteral("path")).toString();
    p.sourceSize = source.value(QStringLiteral("size")).toInteger(0);
    p.sourceSha256 = QByteArray::fromHex(source.value(QStringLiteral("sha256")).toString().toLatin1());
    p.instrumentalFile = root.value(QStringLiteral("instrumentalFile")).toString();
    p.instrumentalMethod = root.value(QStringLiteral("instrumentalMethod")).toString();
    // (An unknown way, from a newer program, is read as the first way.)
    p.instrumentalMethod = projectMusicMethod(p.instrumentalMethod);
    p.fksIntro = root.value(QStringLiteral("fksIntro")).toBool(true);
    p.introMadeFrom = QByteArray::fromHex(root.value(QStringLiteral("introMadeFrom")).toString().toLatin1());
    if (p.introMadeFrom.size() != 32)
        p.introMadeFrom.clear();
    // Saved before the length was recorded: the opening was 3 s then.
    p.introMadeMs = p.introMadeFrom.isEmpty() ? 0
                    : qint64(root.value(QStringLiteral("introMadeMs")).toDouble(double(lyrics::kFksIntroMsBeforeRecorded)));
    if (p.introMadeMs < 0 || p.introMadeMs > lyrics::kMaxIntroMs)
        p.introMadeMs = 0;
    p.voiceFile = root.value(QStringLiteral("voiceFile")).toString();
    if (p.voiceFile.contains(QLatin1Char('/')) || p.voiceFile.contains(QLatin1Char('\\')) || p.voiceFile.startsWith(QLatin1Char('.')))
        p.voiceFile.clear();  // only ever a file beside the project
    p.level = levelFromJson(root.value(QStringLiteral("level")).toObject());
    p.lyricsFile = root.value(QStringLiteral("lyricsFile")).toString();
    p.separationModel = root.value(QStringLiteral("separationModel")).toString();
    p.transcriptionModel = root.value(QStringLiteral("transcriptionModel")).toString();
    for (const QJsonValue v : root.value(QStringLiteral("uncertainLines")).toArray())
        p.uncertainLines.append(v.toString());
    p.created = QDateTime::fromString(root.value(QStringLiteral("created")).toString(), Qt::ISODate);
    p.modified = QDateTime::fromString(root.value(QStringLiteral("modified")).toString(), Qt::ISODate);
    const QJsonArray lineArray = root.value(QStringLiteral("lines")).toArray();
    if (lineArray.size() > kMaxProjectLines)
        return fail(QStringLiteral("the song's project file is damaged"));
    for (const QJsonValue lineValue : lineArray) {
        const QJsonObject lineObject = lineValue.toObject();
        LyricLine line;
        line.startMs = timeFrom(lineObject.value(QStringLiteral("start")));
        line.endMs = timeFrom(lineObject.value(QStringLiteral("end")));
        line.manual = lineObject.value(QStringLiteral("manual")).toBool(false);
        line.wordsTimedByListening = lineObject.value(QStringLiteral("wordsTimedByListening")).toBool(false);
        line.wordsSpread = lineObject.value(QStringLiteral("wordsSpread")).toBool(false);
        line.section = lineObject.value(QStringLiteral("section")).toString().simplified().left(100);
        const QJsonArray wordArray = lineObject.value(QStringLiteral("words")).toArray();
        if (wordArray.isEmpty() || wordArray.size() > kMaxProjectWordsPerLine || !timeAllowed(line.startMs, latest)
            || !timeAllowed(line.endMs, latest))
            return fail(QStringLiteral("the song's project file is damaged"));
        for (const QJsonValue wordValue : wordArray) {
            const QJsonObject w = wordValue.toObject();
            const double confidence = w.value(QStringLiteral("confidence")).toDouble(-1);
            const TimedWord word{w.value(QStringLiteral("text")).toString(), timeFrom(w.value(QStringLiteral("start"))),
                                 timeFrom(w.value(QStringLiteral("end"))),
                                 confidence >= 0 && confidence <= 1 ? confidence : -1};
            if (word.text.size() > kMaxProjectWordLength || !timeAllowed(word.startMs, latest)
                || !timeAllowed(word.endMs, latest))
                return fail(QStringLiteral("the song's project file is damaged"));
            line.words.append(word);
        }
        p.lyrics.lines.append(line);
    }
    // Musical timing (format 2; none in format 1 projects). Anything damaged
    // or out of bounds is left out (it is found again), the lyrics are kept.
    p.timing = timingFromJson(root.value(QStringLiteral("timing")).toObject(), latest);
    for (const QJsonValue v : root.value(QStringLiteral("countIns")).toArray()) {
        if (p.countIns.size() >= kMaxProjectCountIns)
            break;
        const QJsonObject o = v.toObject();
        const qint64 entrance = timeFrom(o.value(QStringLiteral("entranceMs")));
        if (entrance < 0 || entrance > latest)
            continue;
        p.countIns.append(CountIn{entrance, std::clamp(o.value(QStringLiteral("dots")).toInt(0), 0, kMaxCountInDots),
                                  o.value(QStringLiteral("manual")).toBool(false),
                                  o.value(QStringLiteral("enabled")).toBool(true)});
    }
    for (const QJsonValue v : root.value(QStringLiteral("sections")).toArray()) {
        if (p.sections.size() >= kMaxProjectSections)
            break;
        const QJsonObject o = v.toObject();
        const qint64 start = timeFrom(o.value(QStringLiteral("startMs")));
        const qint64 end = timeFrom(o.value(QStringLiteral("endMs")));
        if (start < 0 || end <= start || end > latest)
            continue;
        p.sections.append(SongSection{o.value(QStringLiteral("kind")).toString().left(40),
                                      o.value(QStringLiteral("label")).toString().left(100), start, end,
                                      o.value(QStringLiteral("manual")).toBool(false)});
    }
    for (const QJsonValue v : root.value(QStringLiteral("voiceHeard")).toArray()) {
        if (p.voiceHeard.size() >= kMaxProjectVoiceSpans)
            break;
        const QJsonArray span = v.toArray();
        const qint64 from = timeFrom(span.at(0)), to = timeFrom(span.at(1));
        if (from >= 0 && to > from && to <= latest)
            p.voiceHeard.append({from, to});
    }
    for (const QJsonValue v : root.value(QStringLiteral("heard")).toArray()) {
        if (p.heard.size() >= kMaxProjectHeardWords)
            break;
        const QJsonArray h = v.toArray();
        const QString text = h.at(0).toString();
        const qint64 from = timeFrom(h.at(1)), to = timeFrom(h.at(2));
        const double probability = h.at(3).toDouble(-1);
        if (text.isEmpty() || text.size() > kMaxProjectWordLength || from < 0 || to < from || to > latest)
            continue;
        if (!p.heard.isEmpty() && from < p.heard.last().startMs)
            continue;  // out of order: not trusted
        p.heard.append(HeardWord{text, from, to, probability >= 0 && probability <= 1 ? probability : -1});
    }
    for (const QJsonValue v : root.value(QStringLiteral("checked")).toArray()) {
        if (p.checked.size() >= kMaxProjectChecked)
            break;
        const QString key = v.toString();
        if (!key.isEmpty() && key.size() <= 200)
            p.checked.append(key);
    }
    // (One that cannot be read is left unset: the song is still the song.)
    if (const auto key = music::MusicalKey::parse(
            root.value(QStringLiteral("originalKey")).toString().left(16).toStdString()))
        p.originalKey = key->index();
    const QString songId = root.value(QStringLiteral("songId")).toString();
    if (songId.size() <= 64 && !songId.contains(QLatin1Char('\n')))
        p.songId = songId;
    for (const QJsonValue v : root.value(QStringLiteral("formerNames")).toArray()) {
        const QString name = v.toString();
        if (!name.isEmpty() && name.size() <= 300 && p.formerNames.size() < 50)
            p.formerNames.append(name);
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
    const QByteArray json = file.read(kMaxProjectBytes + 1);
    if (json.size() > kMaxProjectBytes) {
        if (error)
            *error = QStringLiteral("the song's project file is too large (it may be damaged)");
        return false;
    }
    return projectFromJson(json, project, error);
}

} // namespace maker
