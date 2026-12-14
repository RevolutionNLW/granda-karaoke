#include "maker/KaraokeExport.h"

#include "music/MusicalKey.h"

#include "cdg/CdgDecoder.h"
#include "lyrics/ModernLyrics.h"
#include "library/Id3Reader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QMap>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>

namespace maker {

namespace {

void appendFrame(QByteArray& tag, const char id[4], const QString& text)
{
    QByteArray body;
    body.append("\x01\xFF\xFE", 3);  // UTF-16 with byte-order mark
    for (const QChar c : text) {
        body.append(static_cast<char>(static_cast<uchar>(c.unicode() & 0xFF)));
        body.append(static_cast<char>(static_cast<uchar>(c.unicode() >> 8)));
    }
    body.append(char(0));
    body.append(char(0));
    tag.append(id, 4);
    const quint32 size = static_cast<quint32>(body.size());
    tag.append(char((size >> 24) & 0xFF));
    tag.append(char((size >> 16) & 0xFF));
    tag.append(char((size >> 8) & 0xFF));
    tag.append(char(size & 0xFF));
    tag.append(char(0));
    tag.append(char(0));
    tag.append(body);
}

const QString kSourceDescription = QStringLiteral("FKS Source");
const QString kSongDescription = QStringLiteral("FKS Song");

QString decodeText(const QByteArray& bytes, char encoding)
{
    switch (encoding) {
    case 0: return QString::fromLatin1(bytes);
    case 3: return QString::fromUtf8(bytes);
    case 1:
    case 2: {
        const bool little = encoding == 1 && bytes.size() >= 2 && uchar(bytes[0]) == 0xFF && uchar(bytes[1]) == 0xFE;
        const bool bom = encoding == 1 && bytes.size() >= 2
                         && ((uchar(bytes[0]) == 0xFF && uchar(bytes[1]) == 0xFE) || (uchar(bytes[0]) == 0xFE && uchar(bytes[1]) == 0xFF));
        QString text;
        for (qsizetype i = bom ? 2 : 0; i + 1 < bytes.size(); i += 2) {
            const uchar a = uchar(bytes[i]);
            const uchar b = uchar(bytes[i + 1]);
            text.append(QChar(little ? char16_t(a | (b << 8)) : char16_t((a << 8) | b)));
        }
        return text;
    }
    default: return {};
    }
}

bool sameContent(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() == bytes.size() && file.readAll() == bytes;
}

// The same MPEG audio as `audio` (tags aside).
// The original key an MP3's key frame gives (music::MusicalKey::index), -1
// for none.
int keyOf(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return -1;
    const QString key = parseId3v2(file.read(64 * 1024)).initialKey;
    const auto parsed = key.isEmpty() ? std::nullopt : music::MusicalKey::parse(key.toStdString());
    return parsed ? parsed->index() : -1;
}

bool sameAudio(const QString& path, const QByteArray& audio)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() >= audio.size() && mp3Audio(file.readAll()) == audio;
}

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = file.write(bytes) == bytes.size() && file.flush();
    file.close();
    return ok && file.error() == QFileDevice::NoError;
}

} // namespace

QByteArray id3v2Tag(const QString& title, const QString& artist, const QString& source, const QString& songId,
                    const QString& originalKey)
{
    QByteArray frames;
    appendFrame(frames, "TIT2", title);
    appendFrame(frames, "TPE1", artist);
    if (const auto key = music::MusicalKey::parse(originalKey.toStdString()))
        appendFrame(frames, "TKEY", QString::fromStdString(key->name()));
    if (!source.isEmpty())
        appendFrame(frames, "TXXX", kSourceDescription + QChar(0) + source);
    if (!songId.isEmpty())
        appendFrame(frames, "TXXX", kSongDescription + QChar(0) + songId);
    QByteArray tag("ID3");
    tag.append(char(3));  // version 2.3
    tag.append(char(0));
    tag.append(char(0));  // no flags
    const quint32 size = static_cast<quint32>(frames.size());
    tag.append(char((size >> 21) & 0x7F));
    tag.append(char((size >> 14) & 0x7F));
    tag.append(char((size >> 7) & 0x7F));
    tag.append(char(size & 0x7F));
    tag.append(frames);
    return tag;
}

QByteArray mp3Audio(const QByteArray& file)
{
    return lyrics::mpegAudioPayload(file);
}

namespace {

QString id3UserText(const QByteArray& file, const QString& description)
{
    if (file.size() < 10 || !file.startsWith("ID3"))
        return {};
    const int version = uchar(file[3]);
    if (version != 3 && version != 4)
        return {};
    const auto syncsafe = [&](qsizetype at) {
        return (qint64(uchar(file[at]) & 0x7F) << 21) | (qint64(uchar(file[at + 1]) & 0x7F) << 14)
               | (qint64(uchar(file[at + 2]) & 0x7F) << 7) | qint64(uchar(file[at + 3]) & 0x7F);
    };
    const qint64 end = qMin<qint64>(file.size(), 10 + syncsafe(6));
    const uchar flags = uchar(file[5]);
    if (flags & 0x80)
        return {};  // (unsynchronised: rare, and not written here)
    qint64 at = 10;
    if ((flags & 0x40) && at + 4 <= end) {  // an extended header first
        const qint64 size = version == 4 ? syncsafe(at)
                                         : 4 + ((qint64(uchar(file[at])) << 24) | (qint64(uchar(file[at + 1])) << 16)
                                                | (qint64(uchar(file[at + 2])) << 8) | qint64(uchar(file[at + 3])));
        at += size;
    }
    while (at + 10 <= end && file[at] != 0) {
        const QByteArray id = file.mid(at, 4);
        const qint64 size = version == 4 ? syncsafe(at + 4)
                                         : (qint64(uchar(file[at + 4])) << 24) | (qint64(uchar(file[at + 5])) << 16)
                                               | (qint64(uchar(file[at + 6])) << 8) | qint64(uchar(file[at + 7]));
        if (size <= 0 || at + 10 + size > end)
            break;
        if (id == "TXXX" && size > 1) {
            const char encoding = file[at + 10];
            const QString text = decodeText(file.mid(at + 11, size - 1), encoding);
            const qsizetype split = text.indexOf(QChar(0));
            if (split > 0 && text.left(split) == description) {
                QString value = text.mid(split + 1);
                // (UTF-16 values may start with their own byte-order mark.)
                while (!value.isEmpty() && (value.front() == QChar(0xFEFF) || value.back() == QChar(0)))
                    value = value.front() == QChar(0xFEFF) ? value.mid(1) : value.chopped(1);
                return value;
            }
        }
        at += 10 + size;
    }
    return {};
}

} // namespace

QString id3Source(const QByteArray& file)
{
    return id3UserText(file, kSourceDescription);
}

QString id3SongId(const QByteArray& file)
{
    return id3UserText(file, kSongDescription);
}

qint64 mp3DurationMs(const QByteArray& audio)
{
    static const int kbps[2][16] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0},
                                    {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}};
    static const int rates[3][3] = {{44100, 48000, 32000}, {22050, 24000, 16000}, {11025, 12000, 8000}};
    qint64 at = 0;
    qint64 samples = 0;
    int rate = 0;
    const qint64 size = audio.size();
    while (at + 4 <= size) {
        const auto h = [&](int i) { return uchar(audio[at + i]); };
        const int version = (h(1) >> 3) & 3;  // 3: MPEG-1, 2: MPEG-2, 0: MPEG-2.5
        const int layer = (h(1) >> 1) & 3;    // 1: Layer III
        const int bitrate = (h(2) >> 4) & 15;
        const int rateIndex = (h(2) >> 2) & 3;
        if (h(0) != 0xFF || (h(1) & 0xE0) != 0xE0 || version == 1 || layer != 1 || bitrate == 0 || bitrate == 15
            || rateIndex == 3)
            return -1;
        const bool one = version == 3;
        const int frameRate = rates[one ? 0 : version == 2 ? 1 : 2][rateIndex];
        if (rate && frameRate != rate)
            return -1;
        rate = frameRate;
        const int perFrame = one ? 1152 : 576;
        at += qint64(perFrame / 8) * kbps[one ? 0 : 1][bitrate] * 1000 / frameRate + ((h(2) >> 1) & 1);
        samples += perFrame;
    }
    if (at != size || rate == 0)
        return -1;
    return samples * 1000 / rate;
}

QString songFileBase(const QString& artist, const QString& title)
{
    static const QRegularExpression reserved(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1F]"));
    const auto clean = [](QString s) {
        s.replace(reserved, QStringLiteral(" "));
        return s.simplified();
    };
    QString a = clean(artist);
    QString t = clean(title);
    if (t.isEmpty())
        t = QStringLiteral("Untitled");
    QString base = a.isEmpty() ? t : a + QStringLiteral(" - ") + t;
    // No hidden names (a leading dot), which the program keeps for itself.
    while (base.startsWith(QLatin1Char('.')) || base.startsWith(QLatin1Char(' ')))
        base.remove(0, 1);
    if (base.isEmpty())
        base = QStringLiteral("Untitled");
    if (base.size() > 120)
        base = base.left(120).trimmed();
    while (base.endsWith(QLatin1Char('.')) || base.endsWith(QLatin1Char(' ')))
        base.chop(1);
    static const QSet<QString> windowsNames = {
        QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9")};
    // Windows treats "CON", "con.txt", "LPT1.anything" ... as devices: the
    // part before the first dot (and before the .mp3/.cdg) must not be one.
    const QString device = base.section(QLatin1Char('.'), 0, 0).trimmed().toUpper();
    if (base.isEmpty() || windowsNames.contains(device))
        base = QStringLiteral("Song ") + base;
    return base;
}

namespace {

// A song read and checked, as it will be written.
struct Prepared {
    QString failure;  // plain words: the song cannot be exported
    QByteArray audio;
    QByteArray mp3;
    QByteArray cdg;
    QByteArray modern;  // empty: the song has no modern lyrics
    QString source;
    QString songId;
    int originalKey = -1;  // (music::MusicalKey::index)
};

Prepared prepare(const ExportSong& song)
{
    Prepared p;
    QFile mp3In(song.mp3Path);
    QFile cdgIn(song.cdgPath);
    if (!mp3In.open(QIODevice::ReadOnly) || !cdgIn.open(QIODevice::ReadOnly)) {
        p.failure = QStringLiteral("the song's files cannot be read");
        return p;
    }
    p.audio = mp3Audio(mp3In.readAll());
    p.cdg = cdgIn.readAll();
    if (p.audio.isEmpty() || p.cdg.isEmpty()) {
        p.failure = QStringLiteral("the song's files are empty");
        return p;
    }
    if (mp3DurationMs(p.audio) <= 0) {
        p.failure = QStringLiteral("the song's MP3 is damaged");
        return p;
    }
    cdg::CdgDecoder check;
    check.setData(std::vector<std::uint8_t>(p.cdg.begin(), p.cdg.end()));
    if (check.trailingBytes() != 0 || check.graphicsPacketCount() == 0) {
        p.failure = QStringLiteral("the song's lyrics file is damaged");
        return p;
    }
    p.mp3 = id3v2Tag(song.title, song.artist, song.source, song.songId, song.originalKey) + p.audio;
    p.source = song.source;
    p.songId = song.songId;
    if (const auto key = music::MusicalKey::parse(song.originalKey.toStdString()))
        p.originalKey = key->index();
    // Modern lyrics go only with the audio they were made for.
    if (!song.lyricsPath.isEmpty()) {
        lyrics::ModernLyrics parsed;
        QString why = QStringLiteral("cannot be read");
        if (!lyrics::readSidecar(song.lyricsPath, &p.modern, &why) || !lyrics::parse(p.modern, &parsed, &why)) {
            p.failure = QStringLiteral("the song's modern lyrics are damaged (%1)").arg(why);
            return p;
        }
        if (parsed.audioSha256 != QCryptographicHash::hash(p.audio, QCryptographicHash::Sha256)) {
            p.failure = QStringLiteral("the song's modern lyrics were made for other audio");
            return p;
        }
    }
    return p;
}

// What is in the folder under one name, compared with a song.
struct Slot {
    QString name;
    QString mp3Path;
    QString cdgPath;
    QString modernPath;
    // The earlier MP3 while it is being replaced (a hidden name, not a song):
    // it still says whose the slot is if the export stopped there.
    QString setAsidePath;
    bool mp3There = false;
    bool cdgThere = false;
    bool modernThere = false;
    bool mp3Ours = false;
    bool cdgOurs = false;
    bool modernOurs = false;  // (a song without modern lyrics: none there)
    bool hasModern = false;
    // Whose the MP3 there is, by the source it records.
    enum class Owner { Unknown, Ours, Other } owner = Owner::Unknown;

    bool anyThere() const { return mp3There || cdgThere || modernThere; }
    bool same() const { return mp3Ours && cdgOurs && modernOurs; }
    // Free, or part of this very song (an export stopped between its
    // renames, or made before songs had modern lyrics): only what is missing
    // is added; what is there is not touched.
    bool addable() const
    {
        return (!mp3There || mp3Ours) && (!cdgThere || cdgOurs) && (!modernThere || (modernOurs && hasModern));
    }
};

Slot look(const QDir& dir, const QString& name, const Prepared& p, bool received = false)
{
    Slot s;
    s.name = name;
    s.mp3Path = dir.filePath(name + QStringLiteral(".mp3"));
    s.cdgPath = dir.filePath(name + QStringLiteral(".cdg"));
    s.modernPath = dir.filePath(name + QStringLiteral(".fkslyrics"));
    s.setAsidePath = dir.filePath(QStringLiteral(".%1.mp3.replacing").arg(name));
    s.mp3There = QFileInfo::exists(s.mp3Path);
    s.cdgThere = QFileInfo::exists(s.cdgPath);
    s.modernThere = QFileInfo::exists(s.modernPath);
    // An MP3 is the same song's when its audio is (its tags may have been
    // changed since, by the library or by hand: they are kept) - and it gives
    // the original key the song has now (else it is written again with it).
    s.mp3Ours = s.mp3There && sameAudio(s.mp3Path, p.audio) && keyOf(s.mp3Path) == p.originalKey;
    // A received song is kept exactly as sent: its tags too.
    if (received)
        s.mp3Ours = s.mp3There && sameContent(s.mp3Path, p.mp3);
    s.cdgOurs = s.cdgThere && sameContent(s.cdgPath, p.cdg);
    const QString marked = s.mp3There ? s.mp3Path : QFileInfo::exists(s.setAsidePath) ? s.setAsidePath : QString();
    if (!marked.isEmpty() && !p.source.isEmpty()) {
        QFile mp3(marked);
        const QByteArray head = mp3.open(QIODevice::ReadOnly) ? mp3.read(64 * 1024) : QByteArray();
        const QString there = id3Source(head);
        // Which song (two songs may be made from one recording): where only
        // one side says, it is not known to be this song (nor another).
        const QString song = id3SongId(head);
        if (!there.isEmpty()) {
            if (there != p.source || (!song.isEmpty() && !p.songId.isEmpty() && song != p.songId))
                s.owner = Slot::Owner::Other;
            else if (song.isEmpty() == p.songId.isEmpty())
                s.owner = Slot::Owner::Ours;
        }
    }
    // For a received song, files that do not say they are this song are
    // another song's, never an earlier version to replace.
    if (received && s.owner == Slot::Owner::Unknown && (s.mp3There || QFileInfo::exists(s.setAsidePath)))
        s.owner = Slot::Owner::Other;
    if (received && !s.mp3There && !QFileInfo::exists(s.setAsidePath) && (s.cdgThere || s.modernThere))
        s.owner = Slot::Owner::Other;
    s.hasModern = !p.modern.isEmpty();
    s.modernOurs = s.hasModern ? s.modernThere && sameContent(s.modernPath, p.modern) : !s.modernThere;
    return s;
}

QString numbered(const QString& base, int n)
{
    return n == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(n);
}

// The numbers of the song's names in the folder (1: its own name, n:
// "Name (n)"), from what is there: a number taken away leaves no gap.
QList<int> numbersThere(const QDir& dir, const QString& base)
{
    QList<int> numbers;
    const QString prefix = base + QStringLiteral(" (");
    for (const QFileInfo& file : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QString name = file.fileName();
        if (name.startsWith(QLatin1Char('.')) && name.endsWith(QStringLiteral(".mp3.replacing")))
            name = name.mid(1).chopped(int(QStringLiteral(".replacing").size()));
        else if (name.startsWith(QLatin1Char('.')))
            continue;
        const QFileInfo info(name);
        const QString ext = info.suffix().toLower();
        if (ext != QLatin1String("mp3") && ext != QLatin1String("cdg") && ext != QLatin1String("fkslyrics"))
            continue;
        const QString stem = info.completeBaseName();
        if (stem.compare(base, Qt::CaseInsensitive) == 0) {
            numbers << 1;
        } else if (stem.startsWith(prefix, Qt::CaseInsensitive) && stem.endsWith(QLatin1Char(')'))) {
            bool ok = false;
            const int n = stem.mid(prefix.size(), stem.size() - prefix.size() - 1).toInt(&ok);
            if (ok && n >= 2 && n < 1000)
                numbers << n;
        }
    }
    std::sort(numbers.begin(), numbers.end());
    numbers.erase(std::unique(numbers.begin(), numbers.end()), numbers.end());
    return numbers;
}

enum class Kind { None, AlreadyThere, Add, Replace };

struct Choice {
    Kind kind = Kind::None;
    Slot slot;
};

Choice choose(const QDir& dir, const Prepared& p, const QString& base, const QSet<QString>& taken,
              bool received = false)
{
    const QList<int> there = numbersThere(dir, base);
    // The same song already there, under its own name or a numbered one
    // (never one that says it is another song).
    for (const int n : there) {
        const QString name = numbered(base, n);
        if (taken.contains(name.toCaseFolded()))
            continue;
        const Slot s = look(dir, name, p, received);
        if (s.same() && s.owner != Slot::Owner::Other)
            return {Kind::AlreadyThere, s};
    }
    // An earlier export of this song (its source recorded in the MP3).
    for (const int n : there) {
        const QString name = numbered(base, n);
        if (taken.contains(name.toCaseFolded()))
            continue;
        const Slot s = look(dir, name, p, received);
        if (s.owner == Slot::Owner::Ours)
            return {s.addable() ? Kind::Add : Kind::Replace, s};
    }
    // Its own name: free, partly this song, or an earlier version of it
    // (files that do not say which song they are: an export made before
    // songs recorded it, or a song put there by hand).
    if (!taken.contains(base.toCaseFolded())) {
        const Slot s = look(dir, base, p, received);
        if (s.owner != Slot::Owner::Other)
            return {s.addable() ? Kind::Add : Kind::Replace, s};
    }
    // Another song has that name: the next free one.
    for (int n = 2; n < 1000; ++n) {
        const QString name = numbered(base, n);
        if (taken.contains(name.toCaseFolded()))
            continue;
        const Slot s = look(dir, name, p, received);
        if (s.addable() && s.owner != Slot::Owner::Other)
            return {Kind::Add, s};
    }
    return {};
}

} // namespace

QList<int> changedSinceExported(const QList<ExportSong>& songs, const QString& folder)
{
    QList<int> changed;
    const QDir dir(folder);
    if (!dir.exists())
        return changed;
    QSet<QString> taken;
    for (int i = 0; i < songs.size(); ++i) {
        const Prepared p = prepare(songs[i]);
        if (!p.failure.isEmpty())
            continue;
        const QString base = songs[i].preferredFileBase.isEmpty()
            ? songFileBase(songs[i].artist, songs[i].title) : songs[i].preferredFileBase;
        const Choice c = choose(dir, p, base, taken);
        if (c.kind == Kind::None)
            continue;
        taken.insert(c.slot.name.toCaseFolded());
        if (c.kind == Kind::Replace)
            changed << i;
    }
    return changed;
}

namespace {

// Whether the MP3 there says it is this very song.
bool isThisSong(const QString& mp3Path, const ExportSong& song)
{
    if (song.source.isEmpty() || song.songId.isEmpty())
        return false;
    QFile mp3(mp3Path);
    if (!mp3.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = mp3.read(64 * 1024);
    return id3Source(head) == song.source && id3SongId(head) == song.songId;
}

} // namespace

QStringList exportedUnderOtherNames(const ExportSong& song, const QString& folder, const QStringList& inUse)
{
    QStringList names;
    if (song.formerNames.isEmpty())
        return names;
    const QString base = songFileBase(song.artist, song.title);
    const QDir dir(folder);
    for (const QString& former : song.formerNames) {
        if (former.compare(base, Qt::CaseInsensitive) == 0)
            continue;  // (its name again)
        for (const int n : numbersThere(dir, former)) {
            const QString name = numbered(former, n);
            if (names.contains(name, Qt::CaseInsensitive) || inUse.contains(name, Qt::CaseInsensitive))
                continue;
            if (isThisSong(dir.filePath(name + QStringLiteral(".mp3")), song))
                names << name;
        }
    }
    return names;
}

QString takeOutOldExport(const ExportSong& song, const QString& folder, const QString& name, const QString& keepIn)
{
    const QDir dir(folder);
    // Still this song's (the folder may have changed since it was found).
    if (!isThisSong(dir.filePath(name + QStringLiteral(".mp3")), song))
        return QStringLiteral("\"%1\" was left in the folder: it is no longer the same song").arg(name);
    QStringList files;
    for (const QString& ext : {QStringLiteral(".mp3"), QStringLiteral(".cdg"), QStringLiteral(".fkslyrics")}) {
        if (QFileInfo::exists(dir.filePath(name + ext)))
            files << name + ext;
    }
    if (!QDir().mkpath(keepIn))
        return QStringLiteral("\"%1\" was left in the folder: there is no room to keep a copy").arg(name);
    const QDir kept(keepIn);
    QMap<QString, QByteArray> bytes;
    for (const QString& file : files) {
        bytes[file] = readAll(dir.filePath(file));
        if (bytes[file].isEmpty() || QFileInfo::exists(kept.filePath(file))
            || !QFile::copy(dir.filePath(file), kept.filePath(file)) || !sameContent(kept.filePath(file), bytes[file]))
            return QStringLiteral("\"%1\" was left in the folder: a copy could not be kept").arg(name);
    }
    // The MP3 first (what is left of a song without its MP3 is never
    // played); if one cannot go, those gone are put back.
    QStringList removed;
    for (const QString& file : files) {
        if (QFile::remove(dir.filePath(file))) {
            removed << file;
            continue;
        }
        bool back = true;
        for (const QString& r : std::as_const(removed))
            back = QFile::copy(kept.filePath(r), dir.filePath(r)) && sameContent(dir.filePath(r), bytes[r]) && back;
        return back ? QStringLiteral("\"%1\" was left in the folder: it is in use").arg(name)
                    : QStringLiteral("\"%1\" could only be partly taken out of the folder (a copy of all of it is in %2)")
                          .arg(name, QDir::toNativeSeparators(keepIn));
    }
    return {};
}

QList<ExportOutcome> exportSongs(const QList<ExportSong>& songs, const QString& folder, const ExportOptions& options)
{
    QList<ExportOutcome> outcomes;
    const QDir dir(folder);
    QSet<QString> takenThisRun;
    for (const ExportSong& song : songs) {
        ExportOutcome out;
        const auto failed = [&](const QString& why) {
            out.status = ExportOutcome::Status::Failed;
            out.detail = why;
            outcomes.append(out);
        };
        if (!dir.exists()) {
            failed(QStringLiteral("the folder %1 cannot be found").arg(QDir::toNativeSeparators(folder)));
            continue;
        }
        const Prepared prepared = prepare(song);
        if (!prepared.failure.isEmpty()) {
            failed(prepared.failure);
            continue;
        }
        const QString base = song.preferredFileBase.isEmpty()
            ? songFileBase(song.artist, song.title) : song.preferredFileBase;
        const Choice choice = choose(dir, prepared, base, takenThisRun, options.receivedSong);
        if (choice.kind == Kind::None) {
            failed(QStringLiteral("no free name for %1").arg(base));
            continue;
        }
        const Slot& slot = choice.slot;
        takenThisRun.insert(slot.name.toCaseFolded());
        out.mp3Path = slot.mp3Path;
        out.cdgPath = slot.cdgPath;
        if (choice.kind == Kind::AlreadyThere) {
            out.status = ExportOutcome::Status::AlreadyThere;
            outcomes.append(out);
            continue;
        }
        const bool replacing = choice.kind == Kind::Replace;
        if (replacing && (!options.replaceChanged || options.keepEarlierIn.isEmpty())) {
            out.status = ExportOutcome::Status::NotReplaced;
            out.detail = QStringLiteral("an earlier version was exported before; it was left as it is");
            outcomes.append(out);
            continue;
        }
        // The files to write, in order: the CD+G, the modern lyrics, and the
        // MP3 last (a lone .cdg or .fkslyrics is not a song, so a stop part
        // way leaves nothing the library would show half-made, and exporting
        // again completes it). What is already this song's stays as it is;
        // when a song is replaced its MP3 goes first and comes back last
        // (with its own tags, when its audio is unchanged).
        struct Part {
            QString path;
            QString temp;
            QByteArray bytes;
            bool there = false;
        };
        QList<Part> parts;
        const auto temp = [&](const QString& ext) {
            return dir.filePath(QStringLiteral(".%1.%2.partial").arg(slot.name, ext));
        };
        if (!slot.cdgOurs)
            parts.append({slot.cdgPath, temp(QStringLiteral("cdg")), prepared.cdg, slot.cdgThere});
        if (slot.hasModern && !slot.modernOurs)
            parts.append({slot.modernPath, temp(QStringLiteral("fkslyrics")), prepared.modern, slot.modernThere});
        const bool keepMp3 = slot.mp3Ours;
        if (!keepMp3)
            parts.append({slot.mp3Path, temp(QStringLiteral("mp3")), prepared.mp3, slot.mp3There});
        else if (replacing)
            parts.append({slot.mp3Path, temp(QStringLiteral("mp3")), readAll(slot.mp3Path), true});
        // Modern lyrics made for an earlier version, when this one has none.
        const bool staleModern = replacing && !slot.hasModern && slot.modernThere;
        const auto cleanUp = [&parts] {
            for (const Part& part : parts)
                QFile::remove(part.temp);
        };
        bool written = true;
        for (const Part& part : parts)
            written = written && !part.bytes.isEmpty() && writeFile(part.temp, part.bytes) && sameContent(part.temp, part.bytes);
        if (!written) {
            cleanUp();
            failed(QStringLiteral("the song could not be written, or the copy on the drive did not match "
                                  "(is the drive full or read-only?); nothing was changed"));
            continue;
        }
        if (!keepMp3) {
            const Id3Tags tags = readId3Tags(parts.last().temp);
            if (tags.title != song.title || tags.artist != song.artist) {
                cleanUp();
                failed(QStringLiteral("the copy on the drive did not match; nothing was changed"));
                continue;
            }
        }

        // An earlier version: every file of it that changes is copied first
        // (and checked), so that it can always be had back.
        QStringList replaced;  // the paths of the earlier files, kept
        if (replacing) {
            QStringList earlier;
            for (const Part& part : parts) {
                if (part.there)
                    earlier << part.path;
            }
            if (staleModern)
                earlier << slot.modernPath;
            bool kept = QDir().mkpath(options.keepEarlierIn);
            for (const QString& path : std::as_const(earlier)) {
                if (!kept)
                    break;
                const QString copy = QDir(options.keepEarlierIn).filePath(QFileInfo(path).fileName());
                const QByteArray bytes = readAll(path);
                QFile::remove(copy);
                kept = !bytes.isEmpty() && writeFile(copy, bytes) && sameContent(copy, bytes);
                if (kept) {
                    replaced << path;
                    out.keptCopies << copy;
                }
            }
            if (!kept) {
                cleanUp();
                failed(QStringLiteral("the earlier version could not be kept first, so it was not replaced"));
                continue;
            }
        }

        // The changes in the folder, one by one (counted for the tests).
        int changes = 0;
        bool stopped = false;
        const auto change = [&](const std::function<bool()>& step) {
            if (options.failAfterForTesting >= 0 && changes >= options.failAfterForTesting) {
                stopped = options.failWithoutUndoForTesting;
                return false;
            }
            ++changes;
            return step();
        };
        QStringList touched;  // the names changed, in order
        bool named = true;
        if (replacing && slot.mp3There) {
            touched << slot.mp3Path;
            named = change([&] {
                return (!QFileInfo::exists(slot.setAsidePath) || QFile::remove(slot.setAsidePath))
                       && QFile::rename(slot.mp3Path, slot.setAsidePath);
            });
        }
        for (const Part& part : parts) {
            if (!named)
                break;
            // (Modern lyrics of the earlier version go before the MP3 is back.)
            if (part.path == slot.mp3Path && staleModern) {
                touched << slot.modernPath;
                named = change([&] { return QFile::remove(slot.modernPath); });
                if (!named)
                    break;
            }
            touched << part.path;
            named = change([&] {
                return (!part.there || !QFileInfo::exists(part.path) || QFile::remove(part.path))
                       && QFile::rename(part.temp, part.path);
            });
        }
        if (stopped) {
            failed(QStringLiteral("stopped part way (test)"));
            continue;
        }
        // Checked once more, where the files are now.
        bool checked = named;
        for (const Part& part : parts)
            checked = checked && sameContent(part.path, part.bytes);
        if (checked && !keepMp3) {
            const Id3Tags tags = readId3Tags(slot.mp3Path);
            checked = tags.title == song.title && tags.artist == song.artist;
        }
        if (!checked) {
            // Back as it was: what was added goes, what was replaced returns
            // (the MP3 last, so that it is never back without its partners).
            bool undone = true;
            std::sort(touched.begin(), touched.end(), [](const QString& a, const QString& b) {
                return !a.endsWith(QStringLiteral(".mp3")) && b.endsWith(QStringLiteral(".mp3"));
            });
            touched.removeDuplicates();
            for (const QString& path : std::as_const(touched)) {
                if (QFileInfo::exists(path) && !QFile::remove(path))
                    undone = false;
                const int i = int(replaced.indexOf(path));
                if (i >= 0) {
                    const QString copy = out.keptCopies.value(i);
                    undone = QFile::copy(copy, path) && sameContent(path, readAll(copy)) && undone;
                }
            }
            if (undone && QFileInfo::exists(slot.mp3Path))
                QFile::remove(slot.setAsidePath);
            cleanUp();
            if (replacing)
                failed(undone ? QStringLiteral("the song could not be replaced; the earlier version was put back")
                              : QStringLiteral("the song could not be replaced, and the earlier version could not "
                                               "all be put back: it is kept in %1")
                                    .arg(QDir::toNativeSeparators(options.keepEarlierIn)));
            else
                failed(undone ? QStringLiteral("the song could not be written to the drive; nothing was kept")
                              : QStringLiteral("the song could not be written to the drive, and part of it is "
                                               "still there: export it again"));
            continue;
        }
        // The earlier MP3 set aside (now, or by an export that stopped) goes.
        QFile::remove(slot.setAsidePath);
        out.status = replacing ? ExportOutcome::Status::Updated : ExportOutcome::Status::Written;
        if (slot.name != base)
            out.detail = QStringLiteral("saved as \"%1\": another song has that name").arg(slot.name);
        outcomes.append(out);
    }
    return outcomes;
}

} // namespace maker
