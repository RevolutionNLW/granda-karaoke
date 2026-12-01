// "Export for Frankie's Laptop": finished Song Maker songs written as plain
// MP3 + CD+G pairs, then checked the way Frankie's own program will meet
// them: paired by the player, scanned into a library, lyrics decoded.
// Synthetic audio and invented lyrics only.
#include "SongPair.h"
#include "TestMedia.h"
#include "cdg/CdgDecoder.h"
#include "library/Id3Reader.h"
#include "library/LibraryScanner.h"
#include "maker/AudioConvert.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/KaraokeExport.h"
#include "maker/SongLyrics.h"

#include <QDir>
#include <QtEndian>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

using namespace maker;

namespace {

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A finished song as the Song Maker leaves it: an MP3 (with whatever tags)
// and its CD+G, in a folder of its own.
ExportSong makeSong(const QString& folder, const QString& title, const QString& artist, int seconds)
{
    QDir().mkpath(folder);
    ExportSong song{folder + QStringLiteral("/instrumental.mp3"), folder + QStringLiteral("/lyrics.cdg"), title, artist};
    if (!testmedia::writeMp3(song.mp3Path, seconds * 1000))
        qFatal("could not encode synthetic MP3");
    SongLyrics lyrics;
    lyrics.title = title;
    lyrics.artist = artist;
    lyrics.durationMs = seconds * 1000;
    lyrics.lines = linesFromText(QStringLiteral("a little tune\nfor testing"));
    lyrics.lines[0].startMs = 1000;
    lyrics.lines[0].endMs = 2500;
    lyrics.lines[1].startMs = 3000;
    lyrics.lines[1].endMs = 4500;
    QString error;
    if (!completeTimes(lyrics, &error))
        qFatal("%s", qPrintable(error));
    if (!testmedia::writeCdg(song.cdgPath, writeCdgLyrics(lyrics)))
        qFatal("could not write CDG");
    return song;
}

struct LibrarySong {
    QString title;
    QString artist;
    bool playable = false;
};

QList<LibrarySong> scanLibrary(const QString& root, const QString& database)
{
    LibraryScanner scanner(database);
    scanner.setOptions({true, 0});
    QString failure;
    QObject::connect(&scanner, &LibraryScanner::failed, [&](const QString& value) { failure = value; });
    scanner.scan(root);
    if (!failure.isEmpty())
        qFatal("scan failed: %s", qPrintable(failure));
    QList<LibrarySong> songs;
    const QString connection = QUuid::createUuid().toString();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(database);
        if (!db.open())
            qFatal("cannot open catalogue");
        QSqlQuery query(db);
        query.exec(QStringLiteral("SELECT display_title, display_artist, playable FROM songs ORDER BY display_title"));
        while (query.next())
            songs.append({query.value(0).toString(), query.value(1).toString(), query.value(2).toBool()});
    }
    QSqlDatabase::removeDatabase(connection);
    return songs;
}

} // namespace

class TestSongMakerExport : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { gst_init(nullptr, nullptr); }
    void tagsAreReadBackByTheLibrary();
    void oldTagsAreReplaced();
    void fileNamesAreSafeEverywhere();
    void severalSongsExportAndPlayOnTheLaptop();
    void exportingAgainChangesNothing();
    void differentSongWithTheSameNameIsKeptApart();
    void failedExportLeavesNothingBehind();
    void musicIsConvertedForEachStep();
    void conversionCanBeStoppedAndFailsCleanly();
};

namespace {

bool writeFlac(const QString& path, int durationMs)
{
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(
        QStringLiteral("audiotestsrc num-buffers=%1 samplesperbuffer=441 volume=0.2 ! audio/x-raw,rate=44100,channels=2 "
                       "! audioconvert ! flacenc ! filesink name=out").arg(durationMs / 10).toUtf8().constData(), &error);
    if (!pipeline)
        return false;
    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
    g_object_set(sink, "location", QFile::encodeName(path).constData(), nullptr);
    gst_object_unref(sink);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GstBus* bus = gst_element_get_bus(pipeline);
    GstMessage* message = gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND,
                                                     GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    const bool ok = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    if (message)
        gst_message_unref(message);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return ok;
}

struct WavInfo {
    int channels = 0;
    int rate = 0;
    int bits = 0;
    qint64 dataBytes = 0;
};

WavInfo wavInfo(const QString& path)
{
    const QByteArray b = readAll(path);
    WavInfo w;
    if (b.size() < 44 || !b.startsWith("RIFF") || b.mid(8, 4) != "WAVE")
        return w;
    qsizetype at = 12;
    while (at + 8 <= b.size()) {
        const QByteArray id = b.mid(at, 4);
        const quint32 size = qFromLittleEndian<quint32>(b.constData() + at + 4);
        if (id == "fmt ") {
            w.channels = qFromLittleEndian<quint16>(b.constData() + at + 10);
            w.rate = int(qFromLittleEndian<quint32>(b.constData() + at + 12));
            w.bits = qFromLittleEndian<quint16>(b.constData() + at + 22);
        } else if (id == "data") {
            w.dataBytes = qMin<qint64>(size, b.size() - at - 8);
        }
        at += 8 + size + (size & 1);
    }
    return w;
}

} // namespace

void TestSongMakerExport::tagsAreReadBackByTheLibrary()
{
    const QByteArray tag = id3v2Tag(QStringLiteral("Grüße aus Köln"), QStringLiteral("Die Sänger"));
    const Id3Tags tags = parseId3v2(tag + QByteArray(64, '\0'));
    QCOMPARE(tags.title, QStringLiteral("Grüße aus Köln"));
    QCOMPARE(tags.artist, QStringLiteral("Die Sänger"));
    QVERIFY(tags.hasV2);
}

void TestSongMakerExport::oldTagsAreReplaced()
{
    const QByteArray audio("\xFF\xFB\x90\x64 pretend MPEG frames", 24);
    QByteArray v1(128, '\0');
    v1.replace(0, 3, "TAG");
    const QByteArray file = id3v2Tag(QStringLiteral("Old"), QStringLiteral("Old")) + id3v2Tag(QStringLiteral("Older"), QString())
                            + audio + v1;
    QCOMPARE(mp3Audio(file), audio);
    QCOMPARE(mp3Audio(audio), audio);
    QVERIFY(mp3Audio(QByteArray("ID3")).isEmpty());
}

void TestSongMakerExport::fileNamesAreSafeEverywhere()
{
    QCOMPARE(songFileBase(QStringLiteral("Test Singers"), QStringLiteral("Morning Lane")),
             QStringLiteral("Test Singers - Morning Lane"));
    QCOMPARE(songFileBase(QStringLiteral("AC/DC"), QStringLiteral("What? Why: \"Now\"")),
             QStringLiteral("AC DC - What Why Now"));
    QCOMPARE(songFileBase(QString(), QStringLiteral("Solo...")), QStringLiteral("Solo"));
    QCOMPARE(songFileBase(QString(), QString()), QStringLiteral("Untitled"));
    QCOMPARE(songFileBase(QString(), QStringLiteral("con")), QStringLiteral("Song con"));
    QVERIFY(songFileBase(QStringLiteral("A"), QString(300, QLatin1Char('x'))).size() <= 120);
}

void TestSongMakerExport::severalSongsExportAndPlayOnTheLaptop()
{
    QTemporaryDir work;
    QTemporaryDir drive;  // stands in for Frankie's karaoke drive
    // Something already on the drive: never touched.
    QVERIFY(testmedia::writeFile(drive.filePath(QStringLiteral("Existing - Song.mp3")), "mp3"));
    const QByteArray existing = readAll(drive.filePath(QStringLiteral("Existing - Song.mp3")));

    const QList<ExportSong> songs = {
        makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"), QStringLiteral("Test Singers"), 6),
        makeSong(work.filePath(QStringLiteral("two")), QStringLiteral("River Song"), QStringLiteral("Other Band"), 7),
    };
    const QList<ExportOutcome> outcomes = exportSongs(songs, drive.path());
    QCOMPARE(outcomes.size(), 2);
    for (const ExportOutcome& out : outcomes) {
        QVERIFY2(out.status == ExportOutcome::Status::Written, qPrintable(out.detail));
        // The player pairs them as it would any song.
        const SongPairResult pair = resolveSongPair(out.mp3Path);
        QVERIFY2(pair.pair.isValid(), qPrintable(pair.error));
        // The lyrics decode cleanly in the player's decoder.
        cdg::CdgDecoder decoder;
        const QByteArray cdg = readAll(out.cdgPath);
        decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
        decoder.advanceTo(decoder.durationMs());
        QCOMPARE(decoder.skippedInstructions(), std::size_t(0));
        QCOMPARE(decoder.trailingBytes(), std::size_t(0));
    }
    QCOMPARE(QFileInfo(outcomes[0].mp3Path).fileName(), QStringLiteral("Test Singers - Morning Lane.mp3"));
    QCOMPARE(QFileInfo(outcomes[0].cdgPath).fileName(), QStringLiteral("Test Singers - Morning Lane.cdg"));
    const Id3Tags tags = readId3Tags(outcomes[1].mp3Path);
    QCOMPARE(tags.title, QStringLiteral("River Song"));
    QCOMPARE(tags.artist, QStringLiteral("Other Band"));
    // Nothing temporary left; the existing file untouched.
    QCOMPARE(QDir(drive.path()).entryList({QStringLiteral(".*partial")}, QDir::Files | QDir::Hidden).size(), 0);
    QCOMPARE(readAll(drive.filePath(QStringLiteral("Existing - Song.mp3"))), existing);

    // A rescan of the drive puts both songs in the library, named correctly.
    const QList<LibrarySong> library = scanLibrary(drive.path(), work.filePath(QStringLiteral("catalogue.sqlite")));
    QStringList found;
    for (const LibrarySong& s : library) {
        if (s.playable)
            found << s.artist + QStringLiteral(" | ") + s.title;
    }
    QVERIFY2(found.contains(QStringLiteral("Test Singers | Morning Lane")), qPrintable(found.join(QLatin1Char(','))));
    QVERIFY2(found.contains(QStringLiteral("Other Band | River Song")), qPrintable(found.join(QLatin1Char(','))));
}

void TestSongMakerExport::exportingAgainChangesNothing()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    const QList<ExportSong> songs = {
        makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"), QStringLiteral("Test Singers"), 6)};
    const auto first = exportSongs(songs, drive.path());
    QCOMPARE(first[0].status, ExportOutcome::Status::Written);
    const QDateTime written = QFileInfo(first[0].mp3Path).lastModified();
    const auto second = exportSongs(songs, drive.path());
    QCOMPARE(second[0].status, ExportOutcome::Status::AlreadyThere);
    QCOMPARE(second[0].mp3Path, first[0].mp3Path);
    QCOMPARE(QFileInfo(first[0].mp3Path).lastModified(), written);
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files).size(), 2);
}

void TestSongMakerExport::differentSongWithTheSameNameIsKeptApart()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    const auto a = makeSong(work.filePath(QStringLiteral("a")), QStringLiteral("Same Name"), QStringLiteral("Band"), 6);
    const auto b = makeSong(work.filePath(QStringLiteral("b")), QStringLiteral("Same Name"), QStringLiteral("Band"), 8);
    QCOMPARE(exportSongs({a}, drive.path())[0].status, ExportOutcome::Status::Written);
    const auto outcomes = exportSongs({b}, drive.path());
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Written);
    QCOMPARE(QFileInfo(outcomes[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
    QVERIFY(outcomes[0].detail.contains(QStringLiteral("(2)")));
    // Two different songs in one export with the same name, too.
    QTemporaryDir drive2;
    const auto both = exportSongs({a, b}, drive2.path());
    QCOMPARE(QFileInfo(both[1].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
}

void TestSongMakerExport::failedExportLeavesNothingBehind()
{
    QTemporaryDir work;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"), QStringLiteral("Test Singers"), 6);
    // Missing folder.
    auto outcomes = exportSongs({song}, work.filePath(QStringLiteral("no-such-drive")));
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Failed);
    QVERIFY(!outcomes[0].detail.isEmpty());
    // A damaged lyrics file is refused before anything is written.
    QTemporaryDir drive;
    ExportSong damaged = song;
    damaged.cdgPath = work.filePath(QStringLiteral("damaged.cdg"));
    QVERIFY(testmedia::writeFile(damaged.cdgPath, QByteArray(30, '\x09')));
    outcomes = exportSongs({damaged, song}, drive.path());
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Failed);
    QCOMPARE(outcomes[1].status, ExportOutcome::Status::Written);  // the others still go
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden).size(), 2);
#ifndef Q_OS_WIN
    // A read-only drive.
    QTemporaryDir locked;
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    outcomes = exportSongs({song}, locked.path());
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Failed);
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QCOMPARE(QDir(locked.path()).entryList(QDir::Files | QDir::Hidden).size(), 0);
#endif
}

void TestSongMakerExport::musicIsConvertedForEachStep()
{
    QTemporaryDir dir;
    const QString flac = dir.filePath(QStringLiteral("song.flac"));
    const QString mp3 = dir.filePath(QStringLiteral("song.mp3"));
    QVERIFY(writeFlac(flac, 3000));
    QVERIFY(testmedia::writeMp3(mp3, 3000));
    const QByteArray original = readAll(flac);
    for (const QString& source : {flac, mp3}) {
        QString error;
        QList<double> progress;
        const QString wav = dir.filePath(QStringLiteral("mix.wav"));
        QVERIFY2(convertAudio(source, wav, AudioTarget::Wav44kStereo, &error,
                              {{}, [&](double p) { progress.append(p); }}),
                 qPrintable(error));
        WavInfo w = wavInfo(wav);
        QCOMPARE(w.channels, 2);
        QCOMPARE(w.rate, 44100);
        QCOMPARE(w.bits, 16);
        QVERIFY2(qAbs(w.dataBytes / 4 - 3 * 44100) < 44100 / 5, qPrintable(QString::number(w.dataBytes)));
        QVERIFY(!progress.isEmpty() && progress.last() == 1.0);
        const QString small = dir.filePath(QStringLiteral("vocals16k.wav"));
        QVERIFY2(convertAudio(wav, small, AudioTarget::Wav16kMono, &error), qPrintable(error));
        w = wavInfo(small);
        QCOMPARE(w.channels, 1);
        QCOMPARE(w.rate, 16000);
        QVERIFY(qAbs(w.dataBytes / 2 - 3 * 16000) < 16000 / 5);
        const QString encoded = dir.filePath(QStringLiteral("instrumental.mp3"));
        QVERIFY2(convertAudio(wav, encoded, AudioTarget::Mp3, &error), qPrintable(error));
        const qint64 length = audioDurationMs(encoded, &error);
        QVERIFY2(qAbs(length - 3000) < 150, qPrintable(QString::number(length)));
        QVERIFY(readAll(encoded).size() > 10000);
    }
    QCOMPARE(readAll(flac), original);  // the original is only read
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*.partial")}, QDir::Files).size(), 0);
}

void TestSongMakerExport::conversionCanBeStoppedAndFailsCleanly()
{
    QTemporaryDir dir;
    const QString flac = dir.filePath(QStringLiteral("song.flac"));
    QVERIFY(writeFlac(flac, 20000));
    QString error = QStringLiteral("unchanged");
    const QString out = dir.filePath(QStringLiteral("mix.wav"));
    // (Decoding is fast, so the stop is asked for straight away.)
    QVERIFY(!convertAudio(flac, out, AudioTarget::Wav44kStereo, &error, {[] { return true; }, {}}));
    QVERIFY(error.isEmpty());  // stopped, not failed
    QVERIFY(!QFile::exists(out));
    QVERIFY(!QFile::exists(out + QStringLiteral(".partial")));
    // Not music at all, and a missing file.
    const QString text = dir.filePath(QStringLiteral("notes.mp3"));
    QVERIFY(testmedia::writeFile(text, QByteArray(5000, 'x')));
    QVERIFY(!convertAudio(text, out, AudioTarget::Wav44kStereo, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFile::exists(out));
    QVERIFY(!convertAudio(dir.filePath(QStringLiteral("missing.flac")), out, AudioTarget::Mp3, &error));
    QVERIFY(error.contains(QStringLiteral("cannot be read")));
    QCOMPARE(audioDurationMs(text), qint64(-1));
}

QTEST_MAIN(TestSongMakerExport)
#include "tst_songmakerexport.moc"
