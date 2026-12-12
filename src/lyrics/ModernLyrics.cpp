#include "lyrics/ModernLyrics.h"

#include "music/MusicalKey.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

namespace lyrics {

namespace {

constexpr auto kFormat = "fkslyrics";

quint32 syncsafe(const QByteArray& b, qsizetype at)
{
    return (quint32(uchar(b[at]) & 0x7F) << 21) | (quint32(uchar(b[at + 1]) & 0x7F) << 14)
           | (quint32(uchar(b[at + 2]) & 0x7F) << 7) | quint32(uchar(b[at + 3]) & 0x7F);
}

// A whole number of milliseconds within [low, high], or false.
bool timeIn(const QJsonValue& v, qint64 low, qint64 high, qint64* out)
{
    if (!v.isDouble())
        return false;
    const double d = v.toDouble();
    // Range first: converting a number outside qint64 is undefined.
    if (!std::isfinite(d) || d < double(low) || d > double(high) || std::trunc(d) != d)
        return false;
    *out = static_cast<qint64>(d);
    return true;
}

} // namespace

QByteArray mpegAudioPayload(const QByteArray& file)
{
    qsizetype start = 0;
    while (file.size() - start >= 10 && file.mid(start, 3) == "ID3") {
        const bool footer = uchar(file[start + 5]) & 0x10;
        start += 10 + qsizetype(syncsafe(file, start + 6)) + (footer ? 10 : 0);
    }
    if (file.size() - start < 10 && file.mid(start, 3) == "ID3")
        return {};
    qsizetype end = file.size();
    if (end - start >= 128 && file.mid(end - 128, 3) == "TAG")
        end -= 128;
    if (start >= end)
        return {};
    return file.mid(start, end - start);
}

QByteArray mp3AudioSha256(const QString& mp3Path)
{
    QFile file(mp3Path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray payload = mpegAudioPayload(file.readAll());
    return payload.isEmpty() ? QByteArray() : QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
}

QString sidecarPathFor(const QString& mp3Path)
{
    const QFileInfo mp3(mp3Path);
    const QString base = mp3.completeBaseName();
    const QDir dir = mp3.dir();
    const QString exact = dir.filePath(base + QStringLiteral(".fkslyrics"));
    if (QFileInfo(exact).isFile())
        return exact;
    // Any letter case of the extension (and, on case-sensitive disks, of the name).
    for (const QString& name : dir.entryList({base + QStringLiteral(".*")}, QDir::Files)) {
        if (QFileInfo(name).suffix().compare(QStringLiteral("fkslyrics"), Qt::CaseInsensitive) == 0
            && QFileInfo(name).completeBaseName().compare(base, Qt::CaseInsensitive) == 0)
            return dir.filePath(name);
    }
    return {};
}

bool parse(const QByteArray& json, ModernLyrics* out, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (json.size() > kMaxFileBytes)
        return fail(QStringLiteral("too large"));
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("not readable"));
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("format")).toString() != QLatin1String(kFormat))
        return fail(QStringLiteral("not a modern lyrics file"));
    const int version = root.value(QStringLiteral("version")).toInt(0);
    if (version < 1)
        return fail(QStringLiteral("no version"));
    if (version > ModernLyrics::kVersion)
        return fail(QStringLiteral("made by a newer version of the program"));

    ModernLyrics l;
    l.title = root.value(QStringLiteral("title")).toString().left(300);
    l.artist = root.value(QStringLiteral("artist")).toString().left(300);
    // (Optional; one that cannot be read is left out, not a broken file.)
    if (const auto key = music::MusicalKey::parse(root.value(QStringLiteral("originalKey")).toString().left(16).toStdString()))
        l.originalKey = QString::fromStdString(key->name());
    l.style = root.value(QStringLiteral("display")).toObject().value(QStringLiteral("style")).toString(l.style).left(40);
    l.intro = root.value(QStringLiteral("display")).toObject().value(QStringLiteral("intro")).toString().left(40);
    // The parts every file must have, of the right kind (a file without
    // lines would hide a good CD+G behind a blank screen).
    if (!root.value(QStringLiteral("audio")).isObject() || !root.value(QStringLiteral("lines")).isArray()
        || root.value(QStringLiteral("lines")).toArray().isEmpty())
        return fail(QStringLiteral("incomplete"));
    for (const char* optional : {"sections", "countIns"}) {
        const QJsonValue v = root.value(QLatin1String(optional));
        if (!v.isUndefined() && !v.isArray())
            return fail(QStringLiteral("incomplete"));
    }
    if (!root.value(QStringLiteral("timing")).isUndefined() && !root.value(QStringLiteral("timing")).isObject())
        return fail(QStringLiteral("incomplete"));
    const QJsonObject audio = root.value(QStringLiteral("audio")).toObject();
    l.audioFile = audio.value(QStringLiteral("file")).toString().left(500);
    if (!timeIn(audio.value(QStringLiteral("durationMs")), 1, kMaxDurationMs, &l.durationMs))
        return fail(QStringLiteral("no valid length"));
    l.audioSha256 = QByteArray::fromHex(audio.value(QStringLiteral("audioSha256")).toString().toLatin1());
    if (l.audioSha256.size() != 32)
        return fail(QStringLiteral("no audio fingerprint"));
    if (audio.contains(QStringLiteral("offsetMs"))
        && !timeIn(audio.value(QStringLiteral("offsetMs")), -10000, 10000, &l.offsetMs))
        return fail(QStringLiteral("invalid offset"));
    if (audio.contains(QStringLiteral("introMs"))
        && !timeIn(audio.value(QStringLiteral("introMs")), 0, kMaxIntroMs, &l.introMs))
        return fail(QStringLiteral("invalid introduction"));
    const qint64 last = l.durationMs + kEndSlackMs;

    // Lines and words.
    const QJsonArray lines = root.value(QStringLiteral("lines")).toArray();
    if (lines.size() > kMaxLines)
        return fail(QStringLiteral("too many lines"));
    qint64 previousEnd = 0;
    for (const QJsonValue lineValue : lines) {
        const QJsonObject o = lineValue.toObject();
        Line line;
        if (!timeIn(o.value(QStringLiteral("startMs")), 0, last, &line.startMs)
            || !timeIn(o.value(QStringLiteral("endMs")), 0, last, &line.endMs) || line.endMs <= line.startMs)
            return fail(QStringLiteral("a line has invalid times"));
        if (line.startMs < previousEnd)
            return fail(QStringLiteral("lines overlap or are out of order"));
        line.section = o.value(QStringLiteral("section")).toString().left(100);
        const QJsonArray words = o.value(QStringLiteral("words")).toArray();
        if (words.isEmpty() || words.size() > kMaxWordsPerLine)
            return fail(QStringLiteral("a line has no words or too many"));
        qint64 wordFloor = line.startMs;
        for (const QJsonValue wordValue : words) {
            const QJsonObject w = wordValue.toObject();
            Word word;
            word.text = w.value(QStringLiteral("text")).toString();
            if (word.text.isEmpty() || word.text.size() > kMaxWordLength)
                return fail(QStringLiteral("a word is empty or too long"));
            if (!timeIn(w.value(QStringLiteral("startMs")), line.startMs, line.endMs, &word.startMs)
                || !timeIn(w.value(QStringLiteral("endMs")), word.startMs, line.endMs, &word.endMs)
                || word.startMs < wordFloor)
                return fail(QStringLiteral("a word's times are outside its line or out of order"));
            wordFloor = word.startMs;
            line.words.append(word);
        }
        previousEnd = line.endMs;
        l.lines.append(line);
    }

    // Sections.
    const QJsonArray sections = root.value(QStringLiteral("sections")).toArray();
    if (sections.size() > kMaxSections)
        return fail(QStringLiteral("too many sections"));
    for (const QJsonValue v : sections) {
        const QJsonObject o = v.toObject();
        Section s;
        s.kind = o.value(QStringLiteral("kind")).toString().left(40);
        s.label = o.value(QStringLiteral("label")).toString().left(100);
        if (!timeIn(o.value(QStringLiteral("startMs")), 0, last, &s.startMs)
            || !timeIn(o.value(QStringLiteral("endMs")), s.startMs, last, &s.endMs))
            return fail(QStringLiteral("a section has invalid times"));
        l.sections.append(s);
    }

    // Count-ins.
    const QJsonArray countIns = root.value(QStringLiteral("countIns")).toArray();
    if (countIns.size() > kMaxCountIns)
        return fail(QStringLiteral("too many count-ins"));
    for (const QJsonValue v : countIns) {
        const QJsonObject o = v.toObject();
        CountIn c;
        if (!timeIn(o.value(QStringLiteral("entranceMs")), 0, last, &c.entranceMs))
            return fail(QStringLiteral("a count-in has no valid entrance"));
        const QJsonArray beats = o.value(QStringLiteral("beatsMs")).toArray();
        if (beats.isEmpty() || beats.size() > kMaxCountInDots)
            return fail(QStringLiteral("a count-in has no dots or too many"));
        qint64 floor = -1;
        for (const QJsonValue b : beats) {
            qint64 t = 0;
            if (!timeIn(b, 0, c.entranceMs, &t) || t <= floor)
                return fail(QStringLiteral("a count-in's dots are not before its entrance and in order"));
            c.beatsMs.append(t);
            floor = t;
        }
        l.countIns.append(c);
    }

    // Timing map.
    const QJsonObject timing = root.value(QStringLiteral("timing")).toObject();
    l.timing.meter = timing.value(QStringLiteral("meter")).toString().left(8);
    l.timing.confidence = qBound(0.0, timing.value(QStringLiteral("confidence")).toDouble(0), 1.0);
    l.timing.manual = timing.value(QStringLiteral("manual")).toBool(false);
    const QJsonArray anchors = timing.value(QStringLiteral("anchors")).toArray();
    if (anchors.size() > kMaxAnchors)
        return fail(QStringLiteral("too many beat anchors"));
    qint64 lastBeat = -1;
    qint64 lastMs = -1;
    for (const QJsonValue v : anchors) {
        const QJsonObject o = v.toObject();
        TimingAnchor a;
        if (!timeIn(o.value(QStringLiteral("beat")), 0, 1000000, &a.beat)
            || !timeIn(o.value(QStringLiteral("ms")), 0, last, &a.ms) || a.beat <= lastBeat || a.ms <= lastMs)
            return fail(QStringLiteral("beat anchors are invalid or out of order"));
        lastBeat = a.beat;
        lastMs = a.ms;
        l.timing.anchors.append(a);
    }
    *out = l;
    return true;
}

QByteArray serialize(const ModernLyrics& l)
{
    QJsonArray lines;
    for (const Line& line : l.lines) {
        QJsonArray words;
        for (const Word& w : line.words)
            words.append(QJsonObject{{QStringLiteral("text"), w.text},
                                     {QStringLiteral("startMs"), w.startMs},
                                     {QStringLiteral("endMs"), w.endMs}});
        QJsonObject o{{QStringLiteral("startMs"), line.startMs}, {QStringLiteral("endMs"), line.endMs},
                      {QStringLiteral("words"), words}};
        if (!line.section.isEmpty())
            o.insert(QStringLiteral("section"), line.section);
        lines.append(o);
    }
    QJsonArray sections;
    for (const Section& s : l.sections)
        sections.append(QJsonObject{{QStringLiteral("kind"), s.kind}, {QStringLiteral("label"), s.label},
                                    {QStringLiteral("startMs"), s.startMs}, {QStringLiteral("endMs"), s.endMs}});
    QJsonArray countIns;
    for (const CountIn& c : l.countIns) {
        QJsonArray beats;
        for (const qint64 b : c.beatsMs)
            beats.append(b);
        countIns.append(QJsonObject{{QStringLiteral("beatsMs"), beats}, {QStringLiteral("entranceMs"), c.entranceMs}});
    }
    QJsonArray anchors;
    for (const TimingAnchor& a : l.timing.anchors)
        anchors.append(QJsonObject{{QStringLiteral("beat"), a.beat}, {QStringLiteral("ms"), a.ms}});
    QJsonObject root{
        {QStringLiteral("format"), QLatin1String(kFormat)},
        {QStringLiteral("version"), ModernLyrics::kVersion},
        {QStringLiteral("title"), l.title},
        {QStringLiteral("artist"), l.artist},
        {QStringLiteral("audio"), QJsonObject{{QStringLiteral("file"), l.audioFile},
                                              {QStringLiteral("durationMs"), l.durationMs},
                                              {QStringLiteral("audioSha256"), QString::fromLatin1(l.audioSha256.toHex())},
                                              {QStringLiteral("offsetMs"), l.offsetMs},
                                              {QStringLiteral("introMs"), l.introMs}}},
        {QStringLiteral("timing"), QJsonObject{{QStringLiteral("meter"), l.timing.meter},
                                               {QStringLiteral("anchors"), anchors},
                                               {QStringLiteral("confidence"), l.timing.confidence},
                                               {QStringLiteral("manual"), l.timing.manual}}},
        {QStringLiteral("sections"), sections},
        {QStringLiteral("lines"), lines},
        {QStringLiteral("countIns"), countIns},
        {QStringLiteral("display"), QJsonObject{{QStringLiteral("style"), l.style}, {QStringLiteral("intro"), l.intro}}},
    };
    if (const auto key = music::MusicalKey::parse(l.originalKey.toStdString()))
        root.insert(QStringLiteral("originalKey"), QString::fromStdString(key->name()));
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool readSidecar(const QString& path, QByteArray* bytes, QString* why)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (why)
            *why = QStringLiteral("cannot be read");
        return false;
    }
    // Never more than the limit, even if the file grows while it is read.
    *bytes = file.read(kMaxFileBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        if (why)
            *why = QStringLiteral("cannot be read");
        return false;
    }
    if (bytes->size() > kMaxFileBytes) {
        if (why)
            *why = QStringLiteral("too large");
        return false;
    }
    return true;
}

bool loadFor(const QString& mp3Path, ModernLyrics* out, QString* why)
{
    if (why)
        why->clear();
    const QString path = sidecarPathFor(mp3Path);
    if (path.isEmpty())
        return false;
    const auto fail = [why, &path](const QString& reason) {
        if (why)
            *why = QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), reason);
        return false;
    };
    QByteArray bytes;
    QString error;
    if (!readSidecar(path, &bytes, &error))
        return fail(error);
    ModernLyrics parsed;
    if (!parse(bytes, &parsed, &error))
        return fail(error);
    if (mp3AudioSha256(mp3Path) != parsed.audioSha256)
        return fail(QStringLiteral("made for different audio"));
    *out = parsed;
    return true;
}

} // namespace lyrics
