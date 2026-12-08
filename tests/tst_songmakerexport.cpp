// "Export for Frankie's Laptop": finished Song Maker songs written as plain
// MP3 + CD+G pairs, then checked the way Frankie's own program will meet
// them: paired by the player, scanned into a library, lyrics decoded.
// Synthetic audio and invented lyrics only.
#include "GstMp3Startup.h"
#include "KaraokePlayer.h"
#include "LyricsView.h"
#include <QPainter>
#include "SongPair.h"
#include "TestMedia.h"
#include "cdg/CdgDecoder.h"
#include "library/Id3Reader.h"
#include "library/LibraryScanner.h"
#include "maker/AudioConvert.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/KaraokeExport.h"
#include "maker/SongLyrics.h"
#include "maker/SongSaver.h"
#include <cmath>
#include <numbers>
#include <QJsonObject>
#include "maker/ReviewFlags.h"
#include "maker/SoundLevel.h"
#include "maker/PlaybackLyrics.h"
#include "lyrics/ModernLyrics.h"

#include <QDir>
#include <QSet>
#include <QRegularExpression>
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
    void initTestCase()
    {
        gst_init(nullptr, nullptr);
        QVERIFY(gstmp3::serialiseDecoderStartup());  // as the program does
    }
    void tagsAreReadBackByTheLibrary();
    void oldTagsAreReplaced();
    void fileNamesAreSafeEverywhere();
    void severalSongsExportAndPlayOnTheLaptop();
    void exportingAgainChangesNothing();
    void differentSongWithTheSameNameIsKeptApart();
    void failedExportLeavesNothingBehind();
    void anExportStoppedHalfWayIsCompleted();
    void savedSongsAreWholeOrNotThere();
    void exportedSongPlaysWithKeyAndTempo();
    void musicIsConvertedForEachStep();
    void conversionCanBeStoppedAndFailsCleanly();
    void everyOfferedFormatIsRead();
    void macPackageCarriesEveryAudioComponent();
    void modernLyricsAreShownOrTheCdgIsUsed();
    void mp3DelayIsCoveredByTheLyricsOffset();
    void addingModernLyricsNeverEndangersThePair();
    void lastWordsGetTheWholeOffset();
    void aNewSongsLyricsStartFromItsBeginning();
    void aCdgIsShownExactlyAsBefore();
    void theVoiceAndMusicMadeAgainGoWithTheSong();
    void soundLevelIsMeasured();
    void handWorkSurvivesSavingAndReopening();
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
    QCOMPARE(songFileBase(QString(), QStringLiteral("CON.txt")), QStringLiteral("Song CON.txt"));
    QCOMPARE(songFileBase(QString(), QStringLiteral("aux.cdg")), QStringLiteral("Song aux.cdg"));
    QCOMPARE(songFileBase(QString(), QStringLiteral("LPT1.anything")), QStringLiteral("Song LPT1.anything"));
    QCOMPARE(songFileBase(QStringLiteral("Nul"), QStringLiteral("Song")), QStringLiteral("Nul - Song"));
    QCOMPARE(songFileBase(QString(), QStringLiteral(".saving-family")), QStringLiteral("saving-family"));
    QCOMPARE(songFileBase(QString(), QStringLiteral("...")), QStringLiteral("Untitled"));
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

void TestSongMakerExport::anExportStoppedHalfWayIsCompleted()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    const ExportOutcome first = exportSongs({song}, drive.path()).value(0);
    QCOMPARE(first.status, ExportOutcome::Status::Written);
    QVERIFY(QFile::remove(first.mp3Path));  // as if stopped between the two renames
    const ExportOutcome again = exportSongs({song}, drive.path()).value(0);
    QCOMPARE(again.status, ExportOutcome::Status::Written);
    QCOMPARE(again.mp3Path, first.mp3Path);  // the same name, not "(2)"
    QVERIFY(resolveSongPair(again.mp3Path).pair.isValid());
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files).size(), 2);
}

void TestSongMakerExport::savedSongsAreWholeOrNotThere()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    const QString songs = data.filePath(QStringLiteral("My Karaoke Songs"));
    KaraokeProject project;
    project.lyrics.title = song.title;
    project.lyrics.artist = song.artist;
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("a little tune"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2000;
    SavedSong saved;
    QString error;
    QVERIFY2(saveNewSong(project, song.mp3Path, songs, &saved, &error), qPrintable(error));
    QCOMPARE(QFileInfo(saved.folder).fileName(), QStringLiteral("Test Singers - Morning Lane"));
    QVERIFY(resolveSongPair(saved.mp3Path).pair.isValid());
    QCOMPARE(savedSongProjects(songs), QStringList{saved.projectPath});
    // The same name again: a second folder.
    SavedSong second;
    QVERIFY(saveNewSong(project, song.mp3Path, songs, &second, &error));
    QCOMPARE(QFileInfo(second.folder).fileName(), QStringLiteral("Test Singers - Morning Lane (2)"));
    QVERIFY(!second.note.isEmpty());
    // An edit swaps the whole folder; the project and the CD+G agree.
    KaraokeProject loaded;
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    loaded.lyrics.title = QStringLiteral("Morning Lane (Slow)");
    loaded.lyrics.lines[0].startMs = 1500;
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error), qPrintable(error));
    QCOMPARE(readId3Tags(saved.mp3Path).title, QStringLiteral("Morning Lane (Slow)"));
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(loaded.lyrics.lines[0].startMs, qint64(1500));
    QCOMPARE(savedSongProjects(songs).size(), 2);
    // What an interrupted save leaves is put right.
    QDir dir(songs);
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/previous")));
    QVERIFY(dir.rename(QStringLiteral("Test Singers - Morning Lane"),
                       QStringLiteral(".fks-maker/previous/Test Singers - Morning Lane")));
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/saving-abc123")));
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/previous/Test Singers - Morning Lane (2)")));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QVERIFY(dir.exists(QStringLiteral("Test Singers - Morning Lane")));  // put back
    QVERIFY(dir.exists(QStringLiteral("Test Singers - Morning Lane (2)")));  // the newer one kept
    QCOMPARE(QDir(dir.filePath(QStringLiteral(".fks-maker/previous"))).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 0);
    QCOMPARE(QDir(dir.filePath(QStringLiteral(".fks-maker"))).entryList({QStringLiteral("saving-*")}, QDir::Dirs).size(), 0);
    QCOMPARE(dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).filter(QRegularExpression(QStringLiteral("^[^.]"))).size(), 2);
    QCOMPARE(savedSongProjects(songs).size(), 2);
    // A song whose title starts with a dot is an ordinary, visible song.
    project.lyrics.artist.clear();
    project.lyrics.title = QStringLiteral(".saving-family");
    SavedSong dotted;
    QVERIFY(saveNewSong(project, song.mp3Path, songs, &dotted, &error));
    QCOMPARE(QFileInfo(dotted.folder).fileName(), QStringLiteral("saving-family"));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QVERIFY(savedSongProjects(songs).contains(dotted.projectPath));
}

void TestSongMakerExport::exportedSongPlaysWithKeyAndTempo()
{
    // The way Frankie's player meets an exported song: the real playback
    // pipeline (audio to a synchronised fakesink), Key and Tempo changed,
    // lyrics following the audio position.
    QTemporaryDir work;
    QTemporaryDir drive;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    const ExportOutcome out = exportSongs({song}, drive.path()).value(0);
    QCOMPARE(out.status, ExportOutcome::Status::Written);
    const SongPairResult pair = resolveSongPair(out.mp3Path);
    QVERIFY2(pair.pair.isValid(), qPrintable(pair.error));
    KaraokePlayer player(nullptr, "fakesink");
    QString error;
    QObject::connect(&player, &KaraokePlayer::errorOccurred, &player, [&](const QString& e) { error = e; });
    QVERIFY(player.load(pair.pair));
    player.setKeySemitones(2);
    player.setTempoPercent(80);
    player.play();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTRY_VERIFY_WITH_TIMEOUT(player.positionMs() > 1600, 5000);
    QVERIFY(player.decoder().packetsApplied() > 0);
    // The first lyric line is on screen by now (it starts at 1 s).
    int letters = 0;
    for (int y = 12; y < 60; ++y) {
        for (int x = 6; x < 294; ++x)
            letters += player.decoder().pixel(x, y) != 0;
    }
    QVERIFY(letters > 200);
    QCOMPARE(player.keySemitones(), 2);
    QCOMPARE(player.tempoPercent(), 80);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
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

namespace {

// A few seconds of tone through the given encoder chain (from the
// development GStreamer, which has encoders the package does not need).
bool writeEncoded(const QString& path, const QString& chain)
{
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(
        QStringLiteral("audiotestsrc num-buffers=200 samplesperbuffer=441 volume=0.2 ! audio/x-raw,rate=44100,channels=2 "
                       "! audioconvert ! audioresample ! %1 ! filesink name=out").arg(chain).toUtf8().constData(), &error);
    if (!pipeline) {
        g_clear_error(&error);
        return false;
    }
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

} // namespace

void TestSongMakerExport::everyOfferedFormatIsRead()
{
    // Each format the Song Maker's file chooser offers is read and converted
    // (the components it needs are the ones the package must carry).
    QVERIFY2(missingAudioComponents().isEmpty(), qPrintable(missingAudioComponents().join(QLatin1Char(','))));
    QTemporaryDir dir;
    struct Format {
        const char* file;
        const char* chain;
    };
    QList<Format> formats = {{"song.flac", "flacenc"},
                             {"song.mp3", "lamemp3enc"},
                             {"song.wav", "wavenc"},
                             {"song.aiff", "aiffmux"},
                             {"song.ogg", "vorbisenc ! oggmux"},
                             {"song.opus", "audioresample ! audio/x-raw,rate=48000 ! opusenc ! oggmux"}};
#ifdef Q_OS_MACOS
    formats.append(Format{"song.m4a", "atenc ! mp4mux"});
#endif
    for (const Format& f : formats) {
        const QString source = dir.filePath(QLatin1String(f.file));
        QVERIFY2(writeEncoded(source, QLatin1String(f.chain)),
                 qPrintable(QStringLiteral("the development GStreamer cannot write %1 for the test").arg(QLatin1String(f.file))));
        QString error;
        const QString wav = dir.filePath(QStringLiteral("out.wav"));
        QVERIFY2(convertAudio(source, wav, AudioTarget::Wav44kStereo, &error),
                 qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(f.file), error)));
        const qint64 length = audioDurationMs(wav, &error);
        QVERIFY2(qAbs(length - 2000) < 200, qPrintable(QStringLiteral("%1: %2 ms").arg(QLatin1String(f.file)).arg(length)));
        QVERIFY(offeredMusicFormats().contains(QStringLiteral("*.") + QFileInfo(source).suffix()));
    }
}

void TestSongMakerExport::macPackageCarriesEveryAudioComponent()
{
    // The Mac package's plugin list must provide every element the player
    // and the Song Maker use: a missing one is found here, not by the owner
    // ("no element 'wavenc'", 2026-12-04).
    QFile script(QStringLiteral(FKS_SOURCE_DIR "/packaging/macos/package-macos.sh"));
    QVERIFY(script.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(script.readAll());
    const qsizetype from = text.indexOf(QStringLiteral("PLUGINS=("));
    QVERIFY(from >= 0);
    const QString list = text.mid(from + 9, text.indexOf(QLatin1Char(')'), from) - from - 9);
    QSet<QString> packaged;
    for (const QString& line : list.split(QLatin1Char('\n'))) {
        const QString code = line.section(QLatin1Char('#'), 0, 0);
        for (const QString& name : code.split(QLatin1Char(' '), Qt::SkipEmptyParts))
            packaged.insert(name.trimmed());
    }
    QStringList elements;
    for (const char* e : KaraokePlayer::requiredElements())
        elements << QLatin1String(e);
    for (const AudioComponent& c : requiredAudioComponents())
        elements << QLatin1String(c.element);
    QStringList notCarried;
    for (const QString& element : std::as_const(elements)) {
        GstElementFactory* factory = gst_element_factory_find(element.toUtf8().constData());
        QVERIFY2(factory, qPrintable(element + QStringLiteral(" is not in this GStreamer")));
        GstPlugin* plugin = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory));
        gst_object_unref(factory);
        if (!plugin)
            continue;  // built into GStreamer itself
        QString name = QFileInfo(QString::fromUtf8(gst_plugin_get_filename(plugin))).completeBaseName();
        gst_object_unref(plugin);
        if (name.startsWith(QLatin1String("lib")))
            name.remove(0, 3);
        name.remove(0, int(qstrlen("gst")));
#ifndef Q_OS_MACOS
        if (name == QLatin1String("wasapi2") || name == QLatin1String("directsound"))
            continue;  // Windows outputs (the Mac package has osxaudio)
#endif
        if (!packaged.contains(name))
            notCarried << QStringLiteral("%1 (plugin %2)").arg(element, name);
    }
    for (const QString& plugin : requiredAudioPlugins()) {
        if (!packaged.contains(plugin))
            notCarried << QStringLiteral("plugin %1").arg(plugin);
    }
    QVERIFY2(notCarried.isEmpty(), qPrintable(notCarried.join(QStringLiteral(", "))));
}

void TestSongMakerExport::modernLyricsAreShownOrTheCdgIsUsed()
{
    // A made song saved and exported with its modern lyrics; the player
    // uses them only when they are sound and made for this very MP3.
    QTemporaryDir work;
    QTemporaryDir data;
    QTemporaryDir drive;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    KaraokeProject project;
    project.lyrics.title = song.title;
    project.lyrics.artist = song.artist;
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("a little tune\nfor testing"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2500;
    project.lyrics.lines[1].startMs = 3000;
    project.lyrics.lines[1].endMs = 4500;
    SavedSong saved;
    QString error;
    QVERIFY2(saveNewSong(project, song.mp3Path, data.filePath(QStringLiteral("songs")), &saved, &error), qPrintable(error));
    const QString savedModern = QFileInfo(saved.mp3Path).dir().filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
    QVERIFY(QFile::exists(savedModern));
    const ExportOutcome out = exportSongs({ExportSong{saved.mp3Path, saved.cdgPath, song.title, song.artist, savedModern}},
                                          drive.path()).value(0);
    QCOMPARE(out.status, ExportOutcome::Status::Written);
    const QString modernPath = drive.filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
    QVERIFY(QFile::exists(modernPath));

    const auto load = [](const QString& mp3) {
        auto player = std::make_unique<KaraokePlayer>(nullptr, QStringLiteral("fakesink"));
        if (!player->load(resolveSongPair(mp3).pair))
            qFatal("song did not load");
        return player;
    };
    {
        auto player = load(out.mp3Path);
        QVERIFY(player->modernLyrics());
        QCOMPARE(player->modernLyrics()->lines.size(), 2);
        // Times as the player meets them: moved later by the MP3's delay.
        QCOMPARE(player->modernLyrics()->lines[0].startMs, 1000 + kMp3LyricsOffsetMs);
        player->setKeySemitones(-1);
        player->setTempoPercent(110);
        player->play();
        QTRY_VERIFY_WITH_TIMEOUT(player->positionMs() > 1500, 5000);
        QVERIFY(player->decoder().packetsApplied() > 0);  // the CD+G keeps running underneath
        player->stop();
    }
    const QByteArray good = readAll(modernPath);
    const auto withSidecar = [&](const QByteArray& bytes) {
        QFile f(modernPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
            qFatal("cannot write sidecar");
    };
    // Damaged, newer, or made for other audio: the CD+G, exactly as before.
    QByteArray newer = good;
    newer.replace("\"version\":1", "\"version\":2");
    QByteArray otherAudio = good;
    lyrics::ModernLyrics parsed;
    QVERIFY(lyrics::parse(good, &parsed, &error));
    parsed.audioSha256 = QByteArray(32, '\x42');
    otherAudio = lyrics::serialize(parsed);
    for (const QByteArray& bad : {QByteArray("{broken"), newer, otherAudio}) {
        withSidecar(bad);
        auto player = load(out.mp3Path);
        QVERIFY(!player->modernLyrics());
        player->play();
        QTRY_VERIFY_WITH_TIMEOUT(player->positionMs() > 500, 5000);
        QVERIFY(player->decoder().packetsApplied() > 0);
        player->stop();
    }
    // No sidecar at all: exactly as before.
    QFile::remove(modernPath);
    QVERIFY(!load(out.mp3Path)->modernLyrics());
    // Retagging the MP3 (as the export does) keeps the audio fingerprint.
    QCOMPARE(lyrics::mp3AudioSha256(out.mp3Path), lyrics::mp3AudioSha256(saved.mp3Path));
}

void TestSongMakerExport::mp3DelayIsCoveredByTheLyricsOffset()
{
    // A click at exactly 1.000 s, made into an MP3 the way the Song Maker
    // does, then decoded the way the player does: the click arrives later;
    // the lyrics offset must cover that, so lyrics never run ahead.
    QTemporaryDir dir;
    const QString wav = dir.filePath(QStringLiteral("click.wav"));
    {
        const int rate = 44100;
        QByteArray pcm(4 * rate * 4, '\0');
        for (int i = rate; i < rate + 200; ++i) {
            qToLittleEndian<qint16>(26000, pcm.data() + i * 4);
            qToLittleEndian<qint16>(26000, pcm.data() + i * 4 + 2);
        }
        QByteArray header("RIFF");
        const auto le32 = [&header](quint32 v) { char b[4]; qToLittleEndian(v, b); header.append(b, 4); };
        const auto le16 = [&header](quint16 v) { char b[2]; qToLittleEndian(v, b); header.append(b, 2); };
        le32(quint32(36 + pcm.size()));
        header.append("WAVEfmt ");
        le32(16); le16(1); le16(2); le32(rate); le32(rate * 4); le16(4); le16(16);
        header.append("data");
        le32(quint32(pcm.size()));
        QVERIFY(testmedia::writeFile(wav, header + pcm));
    }
    QString error;
    const QString mp3 = dir.filePath(QStringLiteral("click.mp3"));
    QVERIFY2(convertAudio(wav, mp3, AudioTarget::Mp3, &error), qPrintable(error));
    const QString decoded = dir.filePath(QStringLiteral("decoded.wav"));
    QVERIFY2(convertAudio(mp3, decoded, AudioTarget::Wav44kStereo, &error), qPrintable(error));
    const QByteArray bytes = readAll(decoded);
    const qsizetype data = bytes.indexOf("data") + 8;
    QVERIFY(data > 8);
    qint64 clickSample = -1;
    for (qsizetype i = data; i + 4 <= bytes.size(); i += 4) {
        if (qAbs(qFromLittleEndian<qint16>(bytes.constData() + i)) > 12000) {
            clickSample = (i - data) / 4;
            break;
        }
    }
    QVERIFY(clickSample > 0);
    const double delayMs = clickSample * 1000.0 / 44100 - 1000.0;
    qInfo("MP3 start-up delay: %.2f ms (lyrics offset %lld ms)", delayMs, static_cast<long long>(kMp3LyricsOffsetMs));
    QVERIFY2(delayMs <= double(kMp3LyricsOffsetMs), "lyrics would run ahead of the music");
    QVERIFY2(delayMs > double(kMp3LyricsOffsetMs) - 10, "lyrics would lag needlessly");
}

namespace {

// A saved song with modern lyrics, for the export tests.
struct MadeSong {
    SavedSong saved;
    QString modern;
    ExportSong withLyrics;
    ExportSong pairOnly;
};

MadeSong makeModernSong(const QString& work, const QString& data)
{
    const auto song = makeSong(QDir(work).filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    KaraokeProject project;
    project.lyrics.title = song.title;
    project.lyrics.artist = song.artist;
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("a little tune\nfor testing"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2500;
    project.lyrics.lines[1].startMs = 3000;
    project.lyrics.lines[1].endMs = 4500;
    MadeSong made;
    QString error;
    if (!saveNewSong(project, song.mp3Path, QDir(data).filePath(QStringLiteral("songs")), &made.saved, &error))
        qFatal("save failed: %s", qPrintable(error));
    made.modern = QFileInfo(made.saved.mp3Path).dir().filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
    made.withLyrics = ExportSong{made.saved.mp3Path, made.saved.cdgPath, song.title, song.artist, made.modern};
    made.pairOnly = ExportSong{made.saved.mp3Path, made.saved.cdgPath, song.title, song.artist, QString()};
    return made;
}

} // namespace

void TestSongMakerExport::addingModernLyricsNeverEndangersThePair()
{
    QTemporaryDir work;
    QTemporaryDir data;
    QTemporaryDir drive;
    const MadeSong made = makeModernSong(work.path(), data.path());
    // Exported before songs had modern lyrics; then retagged on the drive.
    const ExportOutcome before = exportSongs({made.pairOnly}, drive.path()).value(0);
    QCOMPARE(before.status, ExportOutcome::Status::Written);
    const QByteArray retagged = id3v2Tag(QStringLiteral("Morning Lane (live)"), QStringLiteral("The Test Singers"))
                                + mp3Audio(readAll(before.mp3Path));
    QVERIFY(testmedia::writeFile(before.mp3Path, retagged));
    const QByteArray cdg = readAll(before.cdgPath);
    // Exporting again with the modern lyrics adds only them: the pair (and
    // its new tags) stays exactly as it was, under the same name.
    const ExportOutcome after = exportSongs({made.withLyrics}, drive.path()).value(0);
    QCOMPARE(after.status, ExportOutcome::Status::Written);
    QCOMPARE(after.mp3Path, before.mp3Path);
    QCOMPARE(readAll(before.mp3Path), retagged);
    QCOMPARE(readAll(before.cdgPath), cdg);
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden).size(), 3);
    lyrics::ModernLyrics loaded;
    QString why;
    QVERIFY2(lyrics::loadFor(before.mp3Path, &loaded, &why), qPrintable(why));
    QCOMPARE(exportSongs({made.withLyrics}, drive.path()).value(0).status, ExportOutcome::Status::AlreadyThere);
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden).size(), 3);
#ifndef Q_OS_WIN
    // When the lyrics cannot be added, the pair is untouched.
    QTemporaryDir locked;
    QCOMPARE(exportSongs({made.pairOnly}, locked.path()).value(0).status, ExportOutcome::Status::Written);
    const QString lockedMp3 = locked.filePath(QStringLiteral("Test Singers - Morning Lane.mp3"));
    const QByteArray mp3Bytes = readAll(lockedMp3);
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    QCOMPARE(exportSongs({made.withLyrics}, locked.path()).value(0).status, ExportOutcome::Status::Failed);
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QCOMPARE(readAll(lockedMp3), mp3Bytes);
    QVERIFY(resolveSongPair(lockedMp3).pair.isValid());
    QCOMPARE(QDir(locked.path()).entryList(QDir::Files | QDir::Hidden).size(), 2);
#endif
}

void TestSongMakerExport::lastWordsGetTheWholeOffset()
{
    KaraokeProject project;
    project.lyrics.title = QStringLiteral("Morning Lane");
    project.lyrics.artist = QStringLiteral("Test Singers");
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("all the way\nto the end"));
    project.lyrics.lines[0].startMs = 3000;
    project.lyrics.lines[0].endMs = 4000;
    project.lyrics.lines[1].startMs = 5990;  // the whole line within the last 26 ms
    project.lyrics.lines[1].endMs = 6000;
    QString error;
    QVERIFY2(completeTimes(project.lyrics, &error), qPrintable(error));
    const SongLyrics played = forPlayback(project.lyrics);
    for (int i = 0; i < played.lines.size(); ++i) {
        QCOMPARE(played.lines[i].startMs, project.lyrics.lines[i].startMs + kMp3LyricsOffsetMs);
        QCOMPARE(played.lines[i].endMs, project.lyrics.lines[i].endMs + kMp3LyricsOffsetMs);
        for (int w = 0; w < played.lines[i].words.size(); ++w)
            QCOMPARE(played.lines[i].words[w].endMs, project.lyrics.lines[i].words[w].endMs + kMp3LyricsOffsetMs);
    }
    // Both kinds of lyrics are written from it, and are sound.
    lyrics::ModernLyrics parsed;
    QVERIFY2(lyrics::parse(lyrics::serialize(modernLyricsFor(project, QByteArray(32, '\x01'), QStringLiteral("a.mp3"))),
                           &parsed, &error),
             qPrintable(error));
    QCOMPARE(parsed.lines.last().endMs, 6000 + kMp3LyricsOffsetMs);
    const QByteArray cdg = cdgFor(project);
    cdg::CdgDecoder decoder;
    decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
    QCOMPARE(decoder.trailingBytes(), 0);
}

void TestSongMakerExport::aNewSongsLyricsStartFromItsBeginning()
{
    auto first = std::make_shared<lyrics::ModernLyrics>();
    auto second = std::make_shared<lyrics::ModernLyrics>();
    LyricsView view;
    view.setModernLyrics(first);
    view.setPosition(120000);
    view.setModernLyrics(second);  // the next song, before its audio has moved
    QCOMPARE(view.positionMs(), qint64(0));
    view.setModernLyrics(nullptr);
    QCOMPARE(view.positionMs(), qint64(0));
}

// Songs without modern lyrics (every CD+G song): the CD+G picture, scaled up
// with square blocky pixels in the middle of black, as before the pages.
void TestSongMakerExport::aCdgIsShownExactlyAsBefore()
{
    QImage frame(300, 216, QImage::Format_RGB32);
    for (int y = 0; y < frame.height(); ++y)
        for (int x = 0; x < frame.width(); ++x)
            frame.setPixel(x, y, ((x / 6 + y / 6) % 2) ? qRgb(0x20, 0x40, 0xc0) : qRgb(0xf0, 0xe0, 0x10));
    LyricsView view;
    view.resize(1366, 768);
    view.setFrame(frame);
    const auto expected = [&frame](const QSize& size) {
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        QPainter p(&image);
        p.fillRect(image.rect(), Qt::black);
        const QSize target = frame.size().scaled(size, Qt::KeepAspectRatio);
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(QRect(QPoint((size.width() - target.width()) / 2, (size.height() - target.height()) / 2), target), frame);
        return image;
    };
    const auto shown = [&view] {
        QImage image(view.size(), QImage::Format_ARGB32_Premultiplied);
        view.render(&image);
        return image;
    };
    QCOMPARE(shown(), expected(view.size()));
    // A modern song, then a CD+G song again: the CD+G exactly as before.
    auto modern = std::make_shared<lyrics::ModernLyrics>();
    modern->lines.append(lyrics::Line{1000, 2000, {}, {lyrics::Word{QStringLiteral("hello"), 1000, 2000}}});
    view.setModernLyrics(modern);
    view.setPosition(1500);
    QVERIFY(shown() != expected(view.size()));
    view.setModernLyrics(nullptr);
    QCOMPARE(shown(), expected(view.size()));
    view.resize(1024, 768);
    QCOMPARE(shown(), expected(view.size()));
}

void TestSongMakerExport::theVoiceAndMusicMadeAgainGoWithTheSong()
{
    QTemporaryDir work;
    QTemporaryDir data;
    QTemporaryDir drive;
    const auto first = makeSong(work.filePath(QStringLiteral("first")), QStringLiteral("Morning Lane"),
                                QStringLiteral("Test Singers"), 6);
    const auto again = makeSong(work.filePath(QStringLiteral("again")), QStringLiteral("Other"), QStringLiteral("Way"), 5);
    const auto voice = makeSong(work.filePath(QStringLiteral("voice")), QStringLiteral("Voice"), QStringLiteral("Only"), 5);
    const QByteArray againBefore = readAll(again.mp3Path);
    const QString songs = data.filePath(QStringLiteral("My Karaoke Songs"));
    KaraokeProject project;
    project.lyrics.title = first.title;
    project.lyrics.artist = first.artist;
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("a little tune"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2000;
    SavedSong saved;
    QString error;
    QVERIFY2(saveNewSong(project, first.mp3Path, songs, &saved, &error, voice.mp3Path), qPrintable(error));
    const QDir folder(saved.folder);
    const QString voiceFile = QStringLiteral("Test Singers - Morning Lane.voice.mp3");
    QCOMPARE(readAll(folder.filePath(voiceFile)), readAll(voice.mp3Path));
    KaraokeProject loaded;
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(loaded.voiceFile, voiceFile);
    // The voice is not a song of its own in the library, and is never exported.
    const QList<LibrarySong> library = scanLibrary(songs, data.filePath(QStringLiteral("library.sqlite")));
    QCOMPARE(library.size(), 1);
    const QString modern = folder.filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
    QCOMPARE(exportSongs({ExportSong{saved.mp3Path, saved.cdgPath, first.title, first.artist, modern}}, drive.path())
                 .value(0)
                 .status,
             ExportOutcome::Status::Written);
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files).size(), 3);
    QVERIFY(!QDir(drive.path()).entryList(QDir::Files).join(QLatin1Char('|')).contains(QStringLiteral("voice")));
    // Changing the song keeps its voice.
    loaded.lyrics.lines[0].startMs = 1200;
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error), qPrintable(error));
    QCOMPARE(readAll(folder.filePath(voiceFile)), readAll(voice.mp3Path));
    // Music made again replaces the song's own; the lyrics are made for it
    // (the player accepts them), the voice stays, the new music's file is
    // only read.
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    loaded.instrumentalMethod = QStringLiteral("stems");
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error, again.mp3Path), qPrintable(error));
    QCOMPARE(mp3Audio(readAll(saved.mp3Path)), mp3Audio(againBefore));
    QCOMPARE(readAll(again.mp3Path), againBefore);
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(readId3Tags(saved.mp3Path).title, first.title);
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(loaded.instrumentalMethod, QStringLiteral("stems"));
    QCOMPARE(loaded.lyrics.lines[0].startMs, qint64(1200));
    QCOMPARE(readAll(folder.filePath(voiceFile)), readAll(voice.mp3Path));
    QVERIFY(resolveSongPair(saved.mp3Path).pair.isValid());
}

void TestSongMakerExport::soundLevelIsMeasured()
{
    QTemporaryDir work;
    // 16-bit stereo WAVs: a clean tone at half scale, the same tone pushed
    // past full scale (clipped flat), and a very quiet one.
    const auto wav = [&](const QString& name, double gain, int channels = 2) {
        const int rate = 44100;
        const int frames = rate * 2;
        QByteArray pcm;
        pcm.reserve(frames * channels * 2);
        for (int f = 0; f < frames; ++f) {
            const double v = gain * std::sin(2 * std::numbers::pi * 220 * f / rate);
            const qint16 s = qint16(std::clamp(std::lround(v * 32767), -32768L, 32767L));
            for (int c = 0; c < channels; ++c)
                pcm.append(reinterpret_cast<const char*>(&s), 2);
        }
        QByteArray file("RIFF");
        const auto u32 = [](quint32 v) { return QByteArray(reinterpret_cast<const char*>(&v), 4); };
        const auto u16 = [](quint16 v) { return QByteArray(reinterpret_cast<const char*>(&v), 2); };
        file += u32(quint32(36 + pcm.size())) + "WAVE" + "fmt " + u32(16) + u16(1) + u16(quint16(channels))
                + u32(rate) + u32(quint32(rate * channels * 2)) + u16(quint16(channels * 2)) + u16(16) + "data"
                + u32(quint32(pcm.size())) + pcm;
        const QString path = work.filePath(name);
        testmedia::writeFile(path, file);
        return path;
    };
    SoundLevel level;
    QString error;
    QVERIFY2(measureLevel(wav(QStringLiteral("clean.wav"), 0.5), &level, &error), qPrintable(error));
    QVERIFY(level.measured);
    QVERIFY(qAbs(level.peakDb - -6.02) < 0.1);
    QVERIFY(qAbs(level.loudnessDb - -9.03) < 0.1);  // a sine's RMS is 3 dB under its peak
    QCOMPARE(level.clips, 0);
    QVERIFY2(measureLevel(wav(QStringLiteral("clipped.wav"), 1.5), &level, &error), qPrintable(error));
    QVERIFY(level.peakDb > -0.01);
    // Flattened every half cycle for two seconds: one long clipped place.
    QCOMPARE(level.clips, 1);
    QVERIFY(level.clippedMs > 100);
    QVERIFY(measureLevel(wav(QStringLiteral("quiet.wav"), 0.01, 1), &level, &error));
    QVERIFY(level.loudnessDb < kQuietDb);
    QCOMPARE(level.clips, 0);
    // Kept with the song; damaged values are not believed.
    QCOMPARE(levelFromJson(levelToJson(level)).clips, level.clips);
    QVERIFY(qAbs(levelFromJson(levelToJson(level)).loudnessDb - level.loudnessDb) < 0.01);
    QJsonObject bad = levelToJson(level);
    bad.insert(QStringLiteral("peakDb"), 12);
    QVERIFY(!levelFromJson(bad).measured);
    QVERIFY(!levelFromJson({}).measured);
    // Not a WAV, or a damaged one: refused cheaply.
    testmedia::writeFile(work.filePath(QStringLiteral("bad.wav")), QByteArray("RIFF\x10\0\0\0WAVEfmt \xff\xff\xff\x7f", 24));
    QVERIFY(!measureLevel(work.filePath(QStringLiteral("bad.wav")), &level, &error));
    QVERIFY(!level.measured);
    QVERIFY(!measureLevel(work.filePath(QStringLiteral("missing.wav")), &level, &error));
    // How long it was clipped is time, the same however many channels clip.
    QVERIFY(measureLevel(wav(QStringLiteral("clipped1.wav"), 1.5, 1), &level, &error));
    const qint64 mono = level.clippedMs;
    for (const int channels : {2, 4}) {
        QVERIFY(measureLevel(wav(QStringLiteral("clipped%1.wav").arg(channels), 1.5, channels), &level, &error));
        QVERIFY2(qAbs(level.clippedMs - mono) <= 1,
                 qPrintable(QStringLiteral("%1 vs %2 ms").arg(level.clippedMs).arg(mono)));
    }
    // A file cut short is refused, not measured as if it were the song.
    QByteArray cut = readAll(wav(QStringLiteral("whole.wav"), 0.5));
    cut.chop(cut.size() / 2);
    testmedia::writeFile(work.filePath(QStringLiteral("cut.wav")), cut);
    QVERIFY(!measureLevel(work.filePath(QStringLiteral("cut.wav")), &level, &error));
    // WAVE_FORMAT_EXTENSIBLE: PCM is read, anything else (here float) is not.
    const auto extensible = [&](const QString& name, quint8 subFormat, quint16 extra = 22) {
        const auto u32 = [](quint32 v) { return QByteArray(reinterpret_cast<const char*>(&v), 4); };
        const auto u16 = [](quint16 v) { return QByteArray(reinterpret_cast<const char*>(&v), 2); };
        const QByteArray pcm(44100 * 4 / 10, '\x10');
        QByteArray guid("\x00\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 16);
        guid[0] = char(subFormat);
        QByteArray file("RIFF");
        file += u32(quint32(60 + pcm.size())) + "WAVE" + "fmt " + u32(40) + u16(0xFFFE) + u16(2) + u32(44100)
                + u32(44100 * 4) + u16(4) + u16(16) + u16(extra) + u16(16) + u32(3) + guid + "data"
                + u32(quint32(pcm.size())) + pcm;
        testmedia::writeFile(work.filePath(name), file);
        return work.filePath(name);
    };
    QVERIFY2(measureLevel(extensible(QStringLiteral("ext-pcm.wav"), 1), &level, &error), qPrintable(error));
    QVERIFY(!measureLevel(extensible(QStringLiteral("ext-float.wav"), 3), &level, &error));
    // An extension said to be longer than its header is damaged.
    QVERIFY(!measureLevel(extensible(QStringLiteral("ext-long.wav"), 1, 1000), &level, &error));
    // A clipped song is worth checking; a clean one is not.
    KaraokeProject project;
    project.lyrics.durationMs = 2000;
    QVERIFY(measureLevel(wav(QStringLiteral("clipped.wav"), 1.5), &project.level, &error));
    auto flags = reviewFlags(project);
    QVERIFY(std::any_of(flags.begin(), flags.end(), [](const ReviewFlag& f) { return f.kind == FlagKind::Sound; }));
    QVERIFY(measureLevel(wav(QStringLiteral("clean.wav"), 0.5), &project.level, &error));
    flags = reviewFlags(project);
    QVERIFY(std::none_of(flags.begin(), flags.end(), [](const ReviewFlag& f) { return f.kind == FlagKind::Sound; }));
}

void TestSongMakerExport::handWorkSurvivesSavingAndReopening()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    const QByteArray sourceBefore = readAll(song.mp3Path);
    KaraokeProject project;
    project.lyrics.title = song.title;
    project.lyrics.artist = song.artist;
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("[Verse]\na little tune\nfor testing"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2500;
    project.lyrics.lines[1].startMs = 3000;
    project.lyrics.lines[1].endMs = 4500;
    project.lyrics.lines[1].manual = true;
    project.timing = steadyGrid(120, 0, 6000, Meter{3, 4});
    QString why;
    QVERIFY(setBeatTime(project.timing, 4, 2050, &why));
    project.timing.meterManual = true;
    project.countIns = {CountIn{3000, 3, true, true}};
    project.sections = {SongSection{QStringLiteral("instrumental"), QStringLiteral("Solo"), 4600, 5900, true}};
    project.checked = {QStringLiteral("beat")};
    project.heard = {{QStringLiteral("a"), 1000, 1200, 0.9}};
    updateAutomaticTiming(project);
    QString error;
    QVERIFY(completeTimes(project.lyrics, &error));  // (saving gives each word its time)
    SavedSong saved;
    QVERIFY2(saveNewSong(project, song.mp3Path, data.filePath(QStringLiteral("songs")), &saved, &error), qPrintable(error));
    const auto same = [](KaraokeProject a, KaraokeProject b) {
        a.modified = b.modified = {};
        a.created = b.created = {};
        a.instrumentalFile = b.instrumentalFile;
        a.lyricsFile = b.lyricsFile;
        return projectToJson(a) == projectToJson(b);
    };
    KaraokeProject reopened;
    QVERIFY(loadProject(saved.projectPath, &reopened, &error));
    QVERIFY(same(reopened, project));
    QCOMPARE(reopened.lyrics.lines[0].section, QStringLiteral("Verse"));
    QVERIFY(reopened.lyrics.lines[1].manual);
    QVERIFY(reopened.timing.meterManual);
    QVERIFY(std::any_of(reopened.timing.anchors.begin(), reopened.timing.anchors.end(),
                        [](const BeatAnchor& a) { return a.manual && a.beat == 4 && a.ms == 2050; }));
    QCOMPARE(reopened.countIns.size(), 2);  // the hand-made one, and the first line's
    QVERIFY(std::any_of(reopened.countIns.begin(), reopened.countIns.end(),
                        [](const CountIn& c) { return c.manual && c.entranceMs == 3000 && c.dots == 3; }));
    // Saved again unchanged: still the same.
    QVERIFY2(updateSavedSong(reopened, saved.projectPath, &error), qPrintable(error));
    KaraokeProject again;
    QVERIFY(loadProject(saved.projectPath, &again, &error));
    QVERIFY(same(again, project));
    QCOMPARE(readAll(song.mp3Path), sourceBefore);  // the music it was made from: only read
}

QTEST_MAIN(TestSongMakerExport)
#include "tst_songmakerexport.moc"
