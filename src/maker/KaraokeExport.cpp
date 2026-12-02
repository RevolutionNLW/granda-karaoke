#include "maker/KaraokeExport.h"

#include "cdg/CdgDecoder.h"
#include "library/Id3Reader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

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

quint32 syncsafe(const QByteArray& b, int at)
{
    return (quint32(uchar(b[at]) & 0x7F) << 21) | (quint32(uchar(b[at + 1]) & 0x7F) << 14)
           | (quint32(uchar(b[at + 2]) & 0x7F) << 7) | quint32(uchar(b[at + 3]) & 0x7F);
}

bool sameContent(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() == bytes.size() && file.readAll() == bytes;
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

QByteArray id3v2Tag(const QString& title, const QString& artist)
{
    QByteArray frames;
    appendFrame(frames, "TIT2", title);
    appendFrame(frames, "TPE1", artist);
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
    qsizetype start = 0;
    // Possibly several ID3v2 tags in a row.
    while (file.size() - start >= 10 && file.mid(start, 3) == "ID3") {
        const bool footer = uchar(file[start + 5]) & 0x10;
        start += 10 + qsizetype(syncsafe(file, int(start + 6))) + (footer ? 10 : 0);
    }
    if (file.size() - start < 10 && file.mid(start, 3) == "ID3")
        return {};  // a tag cut short: no audio
    qsizetype end = file.size();
    if (end - start >= 128 && file.mid(end - 128, 3) == "TAG")
        end -= 128;
    if (start >= end)
        return {};
    return file.mid(start, end - start);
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

QList<ExportOutcome> exportSongs(const QList<ExportSong>& songs, const QString& folder)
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
        QFile mp3In(song.mp3Path);
        QFile cdgIn(song.cdgPath);
        if (!mp3In.open(QIODevice::ReadOnly) || !cdgIn.open(QIODevice::ReadOnly)) {
            failed(QStringLiteral("the song's files cannot be read"));
            continue;
        }
        const QByteArray audio = mp3Audio(mp3In.readAll());
        const QByteArray cdg = cdgIn.readAll();
        if (audio.isEmpty() || cdg.isEmpty()) {
            failed(QStringLiteral("the song's files are empty"));
            continue;
        }
        cdg::CdgDecoder check;
        check.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
        if (check.trailingBytes() != 0 || check.graphicsPacketCount() == 0) {
            failed(QStringLiteral("the song's lyrics file is damaged"));
            continue;
        }
        const QByteArray mp3 = id3v2Tag(song.title, song.artist) + audio;

        // A free name: the same song already there is left alone.
        const QString base = songFileBase(song.artist, song.title);
        QString chosen;
        for (int n = 1; n < 1000 && chosen.isEmpty(); ++n) {
            const QString name = n == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(n);
            const QString mp3Path = dir.filePath(name + QStringLiteral(".mp3"));
            const QString cdgPath = dir.filePath(name + QStringLiteral(".cdg"));
            if (takenThisRun.contains(name.toCaseFolded()))
                continue;
            const bool mp3There = QFileInfo::exists(mp3Path);
            const bool cdgThere = QFileInfo::exists(cdgPath);
            const bool mp3Ours = mp3There && sameContent(mp3Path, mp3);
            const bool cdgOurs = cdgThere && sameContent(cdgPath, cdg);
            if (mp3Ours && cdgOurs) {
                out.status = ExportOutcome::Status::AlreadyThere;
                out.mp3Path = mp3Path;
                out.cdgPath = cdgPath;
                chosen = name;
                break;
            }
            // Free, or half of this very song (an export stopped between its
            // two renames): the missing half is added.
            if ((!mp3There || mp3Ours) && (!cdgThere || cdgOurs))
                chosen = name;
        }
        if (chosen.isEmpty()) {
            failed(QStringLiteral("no free name for %1").arg(base));
            continue;
        }
        takenThisRun.insert(chosen.toCaseFolded());
        if (out.status == ExportOutcome::Status::AlreadyThere) {
            outcomes.append(out);
            continue;
        }
        const QString mp3Path = dir.filePath(chosen + QStringLiteral(".mp3"));
        const QString cdgPath = dir.filePath(chosen + QStringLiteral(".cdg"));
        const QString mp3Temp = dir.filePath(QStringLiteral(".%1.mp3.partial").arg(chosen));
        const QString cdgTemp = dir.filePath(QStringLiteral(".%1.cdg.partial").arg(chosen));
        const auto cleanUp = [&] {
            QFile::remove(mp3Temp);
            QFile::remove(cdgTemp);
        };
        if (!writeFile(mp3Temp, mp3) || !writeFile(cdgTemp, cdg)) {
            cleanUp();
            failed(QStringLiteral("the song could not be written (is the drive full or read-only?)"));
            continue;
        }
        // Read back what was written before giving it its name.
        const Id3Tags tags = readId3Tags(mp3Temp);
        if (!sameContent(mp3Temp, mp3) || !sameContent(cdgTemp, cdg) || tags.title != song.title
            || tags.artist != song.artist) {
            cleanUp();
            failed(QStringLiteral("the copy on the drive did not match; nothing was kept"));
            continue;
        }
        // The CD+G first: a lone .cdg is not a song, so a stop between the
        // two renames leaves nothing the library would show half-made, and
        // exporting again completes it. (Half already there: replaced by the
        // identical, checked copy.)
        QFile::remove(cdgPath);
        if (!QFile::rename(cdgTemp, cdgPath)) {
            cleanUp();
            failed(QStringLiteral("the song could not be given its name"));
            continue;
        }
        QFile::remove(mp3Path);
        if (!QFile::rename(mp3Temp, mp3Path)) {
            QFile::remove(cdgPath);
            cleanUp();
            failed(QStringLiteral("the song could not be given its name"));
            continue;
        }
        out.status = ExportOutcome::Status::Written;
        out.mp3Path = mp3Path;
        out.cdgPath = cdgPath;
        if (chosen != base)
            out.detail = QStringLiteral("saved as \"%1\": a different song already had that name").arg(chosen);
        outcomes.append(out);
    }
    return outcomes;
}

} // namespace maker
