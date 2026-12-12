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
#include <QJsonDocument>
#include <QJsonObject>
#include "maker/ReviewFlags.h"
#include "maker/SoundLevel.h"
#include "maker/PlaybackLyrics.h"
#include "maker/CdgIntro.h"
#include "maker/IntroAudio.h"
#include "maker/KeptMusic.h"
#include "cdg/CdgEncoder.h"
#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"

#include <QDir>
#include <QMap>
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
    void anUpdatedSongReplacesItsExportOnlyWhenAsked();
    void aReplacedExportCanAlwaysBeHadBack();
    void anotherSongWithTheSameNameIsKeptApart();
    void aStoppedReplacementNeverMismatchesASong();
    void aStoppedReplacementWithoutModernLyrics();
    void aStoppedReplacementOfANumberedSongIsCompleted();
    void aDamagedMp3IsNotExported();
    void failedExportLeavesNothingBehind();
    void anExportStoppedHalfWayIsCompleted();
    void savedSongsAreWholeOrNotThere();
    void aSavedSongIsRenamedWhole();
    void aRenameStoppedAnywhereLeavesOneWholeSong();
    void theOriginalKeyIsANoteAboutTheSong();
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
    void theOpeningIsExactlyItsLengthOfSilence();
    void theOpeningIsKeptMadeAgainOrTurnedOff();
    void aSongSavedBeforeTheOpeningGetsIt();
    void aSongWithAShorterOpeningGetsTheNewLength();
    void keptMusicIsReplacedWhole();
    void theCdgOpeningFitsItsLength();
    void singingAtOnceIsOnScreenWhenTheMusicStarts();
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

namespace {

// The song's lyrics written again, its first line starting elsewhere (as
// after a timing correction): the same audio, another CD+G.
void retime(const ExportSong& song, int seconds, qint64 firstStartMs)
{
    SongLyrics lyrics;
    lyrics.title = song.title;
    lyrics.artist = song.artist;
    lyrics.durationMs = seconds * 1000;
    lyrics.lines = linesFromText(QStringLiteral("a little tune\nfor testing"));
    lyrics.lines[0].startMs = firstStartMs;
    lyrics.lines[0].endMs = 2500;
    lyrics.lines[1].startMs = 3000;
    lyrics.lines[1].endMs = 4500;
    QString error;
    if (!completeTimes(lyrics, &error))
        qFatal("%s", qPrintable(error));
    if (!testmedia::writeCdg(song.cdgPath, writeCdgLyrics(lyrics)))
        qFatal("could not write CDG");
}

QStringList everything(const QString& folder)
{
    return QDir(folder).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
}

} // namespace

void TestSongMakerExport::anUpdatedSongReplacesItsExportOnlyWhenAsked()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    QTemporaryDir data;
    const auto a = makeSong(work.filePath(QStringLiteral("a")), QStringLiteral("Same Name"), QStringLiteral("Band"), 6);
    const auto b = makeSong(work.filePath(QStringLiteral("b")), QStringLiteral("Same Name"), QStringLiteral("Band"), 8);
    const auto first = exportSongs({a}, drive.path());
    QCOMPARE(first[0].status, ExportOutcome::Status::Written);
    const QByteArray aMp3 = readAll(first[0].mp3Path);
    const QByteArray aCdg = readAll(first[0].cdgPath);
    QVERIFY(changedSinceExported({a}, drive.path()).isEmpty());

    // A newer version of it (another backing, say): found, and left alone
    // unless replacing is asked for.
    QCOMPARE(changedSinceExported({b}, drive.path()), QList<int>({0}));
    // (Exported together with the earlier version, it is another song.)
    QVERIFY(changedSinceExported({a, b}, drive.path()).isEmpty());
    auto outcomes = exportSongs({b}, drive.path());
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::NotReplaced);
    QCOMPARE(outcomes[0].mp3Path, first[0].mp3Path);
    QCOMPARE(readAll(first[0].mp3Path), aMp3);
    QCOMPARE(readAll(first[0].cdgPath), aCdg);
    // (Replacing needs somewhere to keep the earlier files first.)
    QCOMPARE(exportSongs({b}, drive.path(), ExportOptions{true, {}})[0].status, ExportOutcome::Status::NotReplaced);
    QCOMPARE(everything(drive.path()), QStringList({QStringLiteral("Band - Same Name.cdg"), QStringLiteral("Band - Same Name.mp3")}));

    // Replaced when asked: under the same name, checked, the earlier files kept.
    const QString kept = data.filePath(QStringLiteral("replaced/one"));
    outcomes = exportSongs({b}, drive.path(), ExportOptions{true, kept});
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Updated);
    QCOMPARE(outcomes[0].mp3Path, first[0].mp3Path);
    QCOMPARE(mp3Audio(readAll(outcomes[0].mp3Path)), mp3Audio(readAll(b.mp3Path)));
    QCOMPARE(readAll(outcomes[0].cdgPath), readAll(b.cdgPath));
    QCOMPARE(readId3Tags(outcomes[0].mp3Path).title, QStringLiteral("Same Name"));
    QVERIFY(resolveSongPair(outcomes[0].mp3Path).pair.isValid());
    QCOMPARE(outcomes[0].keptCopies.size(), 2);
    QCOMPARE(readAll(QDir(kept).filePath(QStringLiteral("Band - Same Name.mp3"))), aMp3);
    QCOMPARE(readAll(QDir(kept).filePath(QStringLiteral("Band - Same Name.cdg"))), aCdg);
    QCOMPARE(everything(drive.path()), QStringList({QStringLiteral("Band - Same Name.cdg"), QStringLiteral("Band - Same Name.mp3")}));
    // ...and then it is up to date.
    QVERIFY(changedSinceExported({b}, drive.path()).isEmpty());
    QCOMPARE(exportSongs({b}, drive.path(), ExportOptions{true, kept})[0].status, ExportOutcome::Status::AlreadyThere);

    // Only the timing changed: the CD+G is replaced, the MP3 (with any tags
    // changed by hand on the drive) is kept as it is.
    const QByteArray retagged = id3v2Tag(QStringLiteral("Same Name (my tags)"), QStringLiteral("Band")) + mp3Audio(readAll(b.mp3Path));
    QVERIFY(testmedia::writeFile(outcomes[0].mp3Path, retagged));
    retime(b, 8, 1500);
    outcomes = exportSongs({b}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("replaced/two"))});
    QCOMPARE(outcomes[0].status, ExportOutcome::Status::Updated);
    QCOMPARE(readAll(outcomes[0].mp3Path), retagged);
    QCOMPARE(readAll(outcomes[0].cdgPath), readAll(b.cdgPath));
    QCOMPARE(outcomes[0].keptCopies.size(), 2);  // (the MP3 too: it is taken away first)
    QCOMPARE(readAll(data.filePath(QStringLiteral("replaced/two/Band - Same Name.mp3"))), retagged);

    // Two different songs in one export with the same name are both kept.
    QTemporaryDir drive2;
    const auto both = exportSongs({a, b}, drive2.path());
    QCOMPARE(both[0].status, ExportOutcome::Status::Written);
    QCOMPARE(both[1].status, ExportOutcome::Status::Written);
    QCOMPARE(QFileInfo(both[1].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
    QVERIFY(both[1].detail.contains(QStringLiteral("(2)")));
    // Exported again together: both are already there.
    QVERIFY(changedSinceExported({a, b}, drive2.path()).isEmpty());
    const auto again = exportSongs({a, b}, drive2.path());
    QCOMPARE(again[0].status, ExportOutcome::Status::AlreadyThere);
    QCOMPARE(again[1].status, ExportOutcome::Status::AlreadyThere);
}

void TestSongMakerExport::aReplacedExportCanAlwaysBeHadBack()
{
    QTemporaryDir work;
    QTemporaryDir data;
    QTemporaryDir drive;
    const MadeSong made = makeModernSong(work.path(), data.path());
    const ExportOutcome first = exportSongs({made.withLyrics}, drive.path()).value(0);
    QCOMPARE(first.status, ExportOutcome::Status::Written);
    const QString modernPath = drive.filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
    const QByteArray modern = readAll(modernPath);
    QVERIFY(!modern.isEmpty());

    // A newer version without modern lyrics: the earlier ones (made for
    // other audio) go too, kept first.
    const auto newer = makeSong(work.filePath(QStringLiteral("newer")), QStringLiteral("Morning Lane"),
                                QStringLiteral("Test Singers"), 7);
#ifndef Q_OS_WIN
    // Nowhere to keep the earlier files: nothing at all is replaced.
    QTemporaryDir locked;
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    const ExportOutcome refused =
        exportSongs({newer}, drive.path(), ExportOptions{true, QDir(locked.path()).filePath(QStringLiteral("kept"))}).value(0);
    QFile::setPermissions(locked.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QCOMPARE(refused.status, ExportOutcome::Status::Failed);
    QVERIFY(refused.detail.contains(QStringLiteral("not replaced")));
    QCOMPARE(readAll(modernPath), modern);
    QCOMPARE(mp3Audio(readAll(first.mp3Path)), mp3Audio(readAll(made.saved.mp3Path)));
    QCOMPARE(everything(drive.path()).size(), 3);  // (no temporary files left)

    // A drive that cannot be written: the earlier version stays whole.
    QFile::setPermissions(drive.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    const ExportOutcome readOnly =
        exportSongs({newer}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("kept-ro"))}).value(0);
    QFile::setPermissions(drive.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QCOMPARE(readOnly.status, ExportOutcome::Status::Failed);
    QCOMPARE(readAll(modernPath), modern);
    QVERIFY(resolveSongPair(first.mp3Path).pair.isValid());
    QCOMPARE(everything(drive.path()).size(), 3);
#endif
    const QString kept = data.filePath(QStringLiteral("kept"));
    const ExportOutcome updated = exportSongs({newer}, drive.path(), ExportOptions{true, kept}).value(0);
    QCOMPARE(updated.status, ExportOutcome::Status::Updated);
    QCOMPARE(everything(drive.path()), QStringList({QStringLiteral("Test Singers - Morning Lane.cdg"),
                                                    QStringLiteral("Test Singers - Morning Lane.mp3")}));
    QCOMPARE(readAll(QDir(kept).filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"))), modern);
    QCOMPARE(updated.keptCopies.size(), 3);
    QVERIFY(resolveSongPair(updated.mp3Path).pair.isValid());
    lyrics::ModernLyrics none;
    QString why;
    QVERIFY(!lyrics::loadFor(updated.mp3Path, &none, &why));

    // And back to the version with modern lyrics: all three again.
    const ExportOutcome back =
        exportSongs({made.withLyrics}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("kept2"))}).value(0);
    QCOMPARE(back.status, ExportOutcome::Status::Updated);
    QCOMPARE(readAll(modernPath), modern);
    QVERIFY2(lyrics::loadFor(back.mp3Path, &none, &why), qPrintable(why));
    QCOMPARE(everything(drive.path()).size(), 3);
}

void TestSongMakerExport::anotherSongWithTheSameNameIsKeptApart()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    QTemporaryDir data;
    auto a = makeSong(work.filePath(QStringLiteral("a")), QStringLiteral("Same Name"), QStringLiteral("Band"), 6);
    auto b = makeSong(work.filePath(QStringLiteral("b")), QStringLiteral("Same Name"), QStringLiteral("Band"), 8);
    a.source = QStringLiteral("aaaa");
    b.source = QStringLiteral("bbbb");
    const auto first = exportSongs({a}, drive.path());
    QCOMPARE(first[0].status, ExportOutcome::Status::Written);
    QCOMPARE(id3Source(readAll(first[0].mp3Path)), QStringLiteral("aaaa"));
    QCOMPARE(readId3Tags(first[0].mp3Path).title, QStringLiteral("Same Name"));
    const QByteArray aMp3 = readAll(first[0].mp3Path);
    // Another recording with the same name: kept apart, nothing asked.
    QVERIFY(changedSinceExported({b}, drive.path()).isEmpty());
    const auto second = exportSongs({b}, drive.path());
    QCOMPARE(second[0].status, ExportOutcome::Status::Written);
    QCOMPARE(QFileInfo(second[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
    QVERIFY(second[0].detail.contains(QStringLiteral("another song has that name")));
    QCOMPARE(exportSongs({a, b}, drive.path())[1].status, ExportOutcome::Status::AlreadyThere);
    // That song changed (its timing): its own export, "(2)", is the one updated.
    retime(b, 8, 1500);
    QCOMPARE(changedSinceExported({b}, drive.path()), QList<int>({0}));
    const auto updated = exportSongs({b}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("kept"))});
    QCOMPARE(updated[0].status, ExportOutcome::Status::Updated);
    QCOMPARE(updated[0].mp3Path, second[0].mp3Path);
    QCOMPARE(readAll(updated[0].cdgPath), readAll(b.cdgPath));
    QCOMPARE(readAll(first[0].mp3Path), aMp3);  // the other song untouched
    QCOMPARE(everything(drive.path()).size(), 4);

    // Found by its source even when a name before it was taken away.
    auto c = makeSong(work.filePath(QStringLiteral("c")), QStringLiteral("Same Name"), QStringLiteral("Band"), 7);
    c.source = QStringLiteral("cccc");
    QCOMPARE(QFileInfo(exportSongs({c}, drive.path())[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (3).mp3"));
    for (const QString& ext : {QStringLiteral(".mp3"), QStringLiteral(".cdg")})
        QVERIFY(QFile::remove(drive.filePath(QStringLiteral("Band - Same Name (2)") + ext)));
    retime(c, 7, 1500);
    const auto cUpdated = exportSongs({c}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("kept-c"))});
    QCOMPARE(cUpdated[0].status, ExportOutcome::Status::Updated);
    QCOMPARE(QFileInfo(cUpdated[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (3).mp3"));
    // The very same files, said to be another recording: another song.
    ExportSong twin = a;
    twin.source = QStringLiteral("zzzz");
    const auto twinOut = exportSongs({twin}, drive.path());
    QCOMPARE(twinOut[0].status, ExportOutcome::Status::Written);
    QCOMPARE(QFileInfo(twinOut[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
    QCOMPARE(readAll(first[0].mp3Path), aMp3);
    // The source is read from a tag with an extended header too.
    QByteArray frames = id3v2Tag(QStringLiteral("T"), QStringLiteral("A"), QStringLiteral("abc123")).mid(10);
    const QByteArray extended = QByteArray::fromHex("00000006") + QByteArray(6, '\0');
    const quint32 size = quint32(extended.size() + frames.size());
    QByteArray tag("ID3\x03\x00\x40", 6);
    tag.append(char((size >> 21) & 0x7F)).append(char((size >> 14) & 0x7F)).append(char((size >> 7) & 0x7F)).append(char(size & 0x7F));
    QCOMPARE(id3Source(tag + extended + frames + "audio"), QStringLiteral("abc123"));
    QCOMPARE(id3Source(id3v2Tag(QStringLiteral("T"), QStringLiteral("A")) + "audio"), QString());

    // A song whose MP3 says nothing of where it came from (exported by an
    // earlier version, or put there by hand) is taken for this song.
    QTemporaryDir drive2;
    ExportSong unmarked = a;
    unmarked.source.clear();
    QCOMPARE(exportSongs({unmarked}, drive2.path())[0].status, ExportOutcome::Status::Written);
    QCOMPARE(changedSinceExported({b}, drive2.path()), QList<int>({0}));
}

void TestSongMakerExport::aStoppedReplacementNeverMismatchesASong()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const MadeSong made = makeModernSong(work.path(), data.path());
    // The newer version: the same song with its lyrics moved (a new CD+G
    // and new modern lyrics, made for the same audio).
    ExportSong newer = made.withLyrics;
    newer.cdgPath = work.filePath(QStringLiteral("newer.cdg"));
    QVERIFY(QFile::copy(made.withLyrics.cdgPath, newer.cdgPath));
    retime(newer, 6, 1500);
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(made.saved.mp3Path, &modern, &why), qPrintable(why));
    modern.lines[0].startMs += 200;
    modern.lines[0].endMs += 200;
    for (lyrics::Word& w : modern.lines[0].words) {
        w.startMs += 200;
        w.endMs += 200;
    }
    newer.lyricsPath = work.filePath(QStringLiteral("newer.fkslyrics"));
    QVERIFY(testmedia::writeFile(newer.lyricsPath, lyrics::serialize(modern)));
    newer.source = QStringLiteral("cafe");

    for (int stopAt = 0; stopAt <= 4; ++stopAt) {
        for (const bool crash : {false, true}) {
            QTemporaryDir drive;
            ExportSong earlier = made.withLyrics;
            earlier.source = QStringLiteral("cafe");
            const ExportOutcome first = exportSongs({earlier}, drive.path()).value(0);
            QCOMPARE(first.status, ExportOutcome::Status::Written);
            const QString name = QFileInfo(first.mp3Path).completeBaseName();
            const QByteArray oldMp3 = readAll(first.mp3Path);
            const QByteArray oldCdg = readAll(first.cdgPath);
            const QByteArray oldModern = readAll(drive.filePath(name + QStringLiteral(".fkslyrics")));
            ExportOptions options{true, data.filePath(QStringLiteral("kept-%1-%2").arg(stopAt).arg(crash))};
            options.failAfterForTesting = stopAt;
            options.failWithoutUndoForTesting = crash;
            const ExportOutcome out = exportSongs({newer}, drive.path(), options).value(0);
            const QString context = QStringLiteral("stopped after %1, %2").arg(stopAt).arg(crash ? "crash" : "undo");
            if (stopAt >= 4) {  // (all four changes made)
                QCOMPARE(out.status, ExportOutcome::Status::Updated);
                continue;
            }
            QVERIFY2(out.status == ExportOutcome::Status::Failed, qPrintable(context));
            if (!crash) {
                // Undone: the earlier version exactly, nothing else.
                QVERIFY2(out.detail.contains(QStringLiteral("put back")), qPrintable(out.detail));
                QCOMPARE(readAll(first.mp3Path), oldMp3);
                QCOMPARE(readAll(first.cdgPath), oldCdg);
                QCOMPARE(readAll(drive.filePath(name + QStringLiteral(".fkslyrics"))), oldModern);
                QCOMPARE(everything(drive.path()).size(), 3);
                continue;
            }
            // Stopped dead: never an MP3 beside lyrics of another version.
            if (QFileInfo::exists(first.mp3Path)) {
                QCOMPARE(readAll(first.mp3Path), oldMp3);
                QCOMPARE(readAll(first.cdgPath), oldCdg);
                QCOMPARE(readAll(drive.filePath(name + QStringLiteral(".fkslyrics"))), oldModern);
            }
            // Exported again: completed as the newer version.
            const ExportOutcome again = exportSongs({newer}, drive.path(),
                                                    ExportOptions{true, data.filePath(QStringLiteral("again-%1").arg(stopAt))})
                                            .value(0);
            QVERIFY2(again.status == ExportOutcome::Status::Updated || again.status == ExportOutcome::Status::Written,
                     qPrintable(context + QStringLiteral(": ") + again.detail));
            QCOMPARE(readAll(first.cdgPath), readAll(newer.cdgPath));
            QCOMPARE(readAll(drive.filePath(name + QStringLiteral(".fkslyrics"))), readAll(newer.lyricsPath));
            QCOMPARE(mp3Audio(readAll(first.mp3Path)), mp3Audio(oldMp3));
            QVERIFY(lyrics::loadFor(first.mp3Path, &modern, &why));
            // (Only the temporary files of the stopped export are left over.)
            for (const QString& file : everything(drive.path()))
                QVERIFY2(!file.startsWith(QLatin1Char('.')) || file.endsWith(QStringLiteral(".partial")), qPrintable(file));
            QCOMPARE(QDir(drive.path()).entryList({QStringLiteral("*.mp3")}, QDir::Files).size(), 1);
        }
    }
}

void TestSongMakerExport::aStoppedReplacementWithoutModernLyrics()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const MadeSong made = makeModernSong(work.path(), data.path());
    ExportSong earlier = made.withLyrics;
    earlier.source = QStringLiteral("cafe");
    // A newer version (other audio) without modern lyrics.
    ExportSong newer = makeSong(work.filePath(QStringLiteral("newer")), QStringLiteral("Morning Lane"),
                                QStringLiteral("Test Singers"), 7);
    newer.source = QStringLiteral("cafe");
    for (int stopAt = 0; stopAt <= 4; ++stopAt) {
        QTemporaryDir drive;
        const ExportOutcome first = exportSongs({earlier}, drive.path()).value(0);
        QCOMPARE(first.status, ExportOutcome::Status::Written);
        const QString modernPath = drive.filePath(QStringLiteral("Test Singers - Morning Lane.fkslyrics"));
        ExportOptions options{true, data.filePath(QStringLiteral("kept-%1").arg(stopAt))};
        options.failAfterForTesting = stopAt;
        options.failWithoutUndoForTesting = true;
        exportSongs({newer}, drive.path(), options);
        // Whenever there is an MP3, its lyrics are its own.
        if (QFileInfo::exists(first.mp3Path)) {
            lyrics::ModernLyrics modern;
            QString why;
            const bool newMp3 = mp3Audio(readAll(first.mp3Path)) == mp3Audio(readAll(newer.mp3Path));
            QVERIFY2(newMp3 ? !QFileInfo::exists(modernPath) : lyrics::loadFor(first.mp3Path, &modern, &why),
                     qPrintable(QStringLiteral("stopped after %1").arg(stopAt)));
            QCOMPARE(readAll(first.cdgPath), newMp3 ? readAll(newer.cdgPath) : readAll(earlier.cdgPath));
        }
    }
}

void TestSongMakerExport::aStoppedReplacementOfANumberedSongIsCompleted()
{
    QTemporaryDir work;
    QTemporaryDir data;
    auto a = makeSong(work.filePath(QStringLiteral("a")), QStringLiteral("Same Name"), QStringLiteral("Band"), 6);
    auto b = makeSong(work.filePath(QStringLiteral("b")), QStringLiteral("Same Name"), QStringLiteral("Band"), 8);
    a.source = QStringLiteral("aaaa");
    b.source = QStringLiteral("bbbb");
    for (int stopAt = 1; stopAt <= 2; ++stopAt) {
        QTemporaryDir drive;
        QCOMPARE(exportSongs({a}, drive.path())[0].status, ExportOutcome::Status::Written);
        ExportSong earlierB = b;
        QVERIFY(QFile::copy(b.cdgPath, work.filePath(QStringLiteral("b-earlier-%1.cdg").arg(stopAt))));
        earlierB.cdgPath = work.filePath(QStringLiteral("b-earlier-%1.cdg").arg(stopAt));
        retime(earlierB, 8, 1200);
        const auto second = exportSongs({earlierB}, drive.path());
        QCOMPARE(QFileInfo(second[0].mp3Path).fileName(), QStringLiteral("Band - Same Name (2).mp3"));
        // Replaced, and stopped part way (the earlier MP3 set aside).
        ExportOptions options{true, data.filePath(QStringLiteral("kept-%1").arg(stopAt))};
        options.failAfterForTesting = stopAt;
        options.failWithoutUndoForTesting = true;
        exportSongs({b}, drive.path(), options);
        QVERIFY(!QFileInfo::exists(second[0].mp3Path));
        // Exported again: completed in its own place, nothing left over.
        const auto again = exportSongs({b}, drive.path(), ExportOptions{true, data.filePath(QStringLiteral("again-%1").arg(stopAt))});
        QVERIFY2(again[0].status != ExportOutcome::Status::Failed, qPrintable(again[0].detail));
        QCOMPARE(again[0].mp3Path, second[0].mp3Path);
        QCOMPARE(readAll(again[0].cdgPath), readAll(b.cdgPath));
        QCOMPARE(id3Source(readAll(again[0].mp3Path)), QStringLiteral("bbbb"));
        for (const QString& file : everything(drive.path()))
            QVERIFY2(!file.endsWith(QStringLiteral(".replacing")) && !file.contains(QStringLiteral("(3)")), qPrintable(file));
        QCOMPARE(QDir(drive.path()).entryList({QStringLiteral("*.mp3")}, QDir::Files).size(), 2);
    }
}

void TestSongMakerExport::aDamagedMp3IsNotExported()
{
    QTemporaryDir work;
    QTemporaryDir drive;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Morning Lane"),
                               QStringLiteral("Test Singers"), 6);
    const QByteArray audio = mp3Audio(readAll(song.mp3Path));
    const qint64 ms = mp3DurationMs(audio);
    QVERIFY2(ms > 5900 && ms < 6200, qPrintable(QString::number(ms)));
    QCOMPARE(mp3DurationMs(audio.left(audio.size() - 100)), qint64(-1));  // cut short
    QCOMPARE(mp3DurationMs(QByteArray(4000, '\x55')), qint64(-1));
    QCOMPARE(mp3DurationMs({}), qint64(-1));
    ExportSong cut = song;
    cut.mp3Path = work.filePath(QStringLiteral("cut.mp3"));
    QVERIFY(testmedia::writeFile(cut.mp3Path, readAll(song.mp3Path).chopped(100)));
    const ExportOutcome out = exportSongs({cut}, drive.path()).value(0);
    QCOMPARE(out.status, ExportOutcome::Status::Failed);
    QVERIFY(out.detail.contains(QStringLiteral("damaged")));
    QVERIFY(everything(drive.path()).isEmpty());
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

namespace {

// Every file of a saved song, by name, with its bytes.
QMap<QString, QByteArray> songFiles(const QString& folder)
{
    QMap<QString, QByteArray> files;
    for (const QFileInfo& f : QDir(folder).entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot))
        files.insert(f.fileName(), readAll(f.absoluteFilePath()));
    return files;
}

// A saved song with hand work of every kind, its voice and the opening.
SavedSong saveRichSong(const ExportSong& song, const QString& songs, KaraokeProject* made)
{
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
    project.timing.meterManual = true;
    project.countIns = {CountIn{3000, 3, true, true}};
    project.sections = {SongSection{QStringLiteral("instrumental"), QStringLiteral("Solo"), 4600, 5900, true}};
    project.checked = {QStringLiteral("beat")};
    project.heard = {{QStringLiteral("a"), 1000, 1200, 0.9}};
    project.instrumentalMethod = QStringLiteral("roformer");
    project.sourceSha256 = QByteArray(32, '\x5a');
    updateAutomaticTiming(project);
    QString error;
    if (!completeTimes(project.lyrics, &error))
        qFatal("%s", qPrintable(error));
    SavedSong saved;
    if (!saveNewSong(project, song.mp3Path, songs, &saved, &error, song.mp3Path))
        qFatal("save failed: %s", qPrintable(error));
    if (made && !loadProject(saved.projectPath, made, &error))
        qFatal("%s", qPrintable(error));
    return saved;
}

} // namespace

void TestSongMakerExport::aSavedSongIsRenamedWhole()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("1-10 Tar And Cement"), QString(), 6);
    const QByteArray sourceBefore = readAll(song.mp3Path);
    const QString songs = data.filePath(QStringLiteral("My Karaoke Songs"));
    KaraokeProject before;
    const SavedSong saved = saveRichSong(song, songs, &before);
    QCOMPARE(QFileInfo(saved.folder).fileName(), QStringLiteral("1-10 Tar And Cement"));
    const QMap<QString, QByteArray> filesBefore = songFiles(saved.folder);
    QCOMPARE(filesBefore.size(), 6);  // MP3, music, voice, CD+G, modern lyrics, project

    // Renamed: one folder, every file under the new name, nothing made again.
    SavedSong renamed;
    QString error;
    QVERIFY2(renameSavedSong(saved.projectPath, QStringLiteral("  Tar and Cement "), QStringLiteral("Joe Dolan"),
                             &renamed, &error),
             qPrintable(error));
    const QString base = QStringLiteral("Joe Dolan - Tar and Cement");
    QCOMPARE(QFileInfo(renamed.folder).fileName(), base);
    QVERIFY(renamed.note.isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{renamed.projectPath});
    QVERIFY(!QFileInfo::exists(saved.folder));
    const QMap<QString, QByteArray> filesAfter = songFiles(renamed.folder);
    QCOMPARE(filesAfter.keys(), (QStringList{base + ".cdg", base + ".fkslyrics", base + ".fksproj",
                                             base + ".instrumental.mp3", base + ".mp3", base + ".voice.mp3"}));
    // The music, the voice and the opening exactly as they were; the MP3
    // that plays has the new tags on the same audio.
    QCOMPARE(filesAfter[base + ".instrumental.mp3"], filesBefore["1-10 Tar And Cement.instrumental.mp3"]);
    QCOMPARE(filesAfter[base + ".voice.mp3"], filesBefore["1-10 Tar And Cement.voice.mp3"]);
    QCOMPARE(mp3Audio(filesAfter[base + ".mp3"]), mp3Audio(filesBefore["1-10 Tar And Cement.mp3"]));
    const Id3Tags tags = readId3Tags(renamed.mp3Path);
    QCOMPARE(tags.title, QStringLiteral("Tar and Cement"));
    QCOMPARE(tags.artist, QStringLiteral("Joe Dolan"));
    // The project: only the names changed (the words and their times,
    // count-ins, sections, beat, checks, what was heard, the music's way).
    KaraokeProject after;
    QVERIFY(loadProject(renamed.projectPath, &after, &error));
    QCOMPARE(after.lyrics.title, QStringLiteral("Tar and Cement"));
    QCOMPARE(after.lyrics.artist, QStringLiteral("Joe Dolan"));
    QCOMPARE(after.instrumentalFile, base + ".instrumental.mp3");
    QCOMPARE(after.voiceFile, base + ".voice.mp3");
    QCOMPARE(after.lyricsFile, base + ".cdg");
    QCOMPARE(after.introMadeFrom, before.introMadeFrom);
    QCOMPARE(after.introMadeMs, lyrics::kFksIntroMs);
    QCOMPARE(after.created, before.created);
    QCOMPARE(after.formerNames, QStringList{QStringLiteral("1-10 Tar And Cement")});  // (its exports found again)
    KaraokeProject a = after;
    KaraokeProject b = before;
    for (KaraokeProject* p : {&a, &b}) {
        p->lyrics.title.clear();
        p->lyrics.artist.clear();
        p->instrumentalFile.clear();
        p->voiceFile.clear();
        p->lyricsFile.clear();
        p->formerNames.clear();
        p->modified = {};
    }
    QCOMPARE(projectToJson(a), projectToJson(b));
    // It plays: the pair is found from the MP3, the modern lyrics belong to
    // it, and they are the same lyrics as before (moved by the same opening).
    QVERIFY(resolveSongPair(renamed.mp3Path).pair.isValid());
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(renamed.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.audioFile, base + ".mp3");
    QCOMPARE(shown.introMs, lyrics::kFksIntroMs);
    lyrics::ModernLyrics old;
    QVERIFY(lyrics::parse(filesBefore["1-10 Tar And Cement.fkslyrics"], &old, &why));
    QCOMPARE(shown.lines.size(), old.lines.size());
    for (int i = 0; i < shown.lines.size(); ++i)
        QCOMPARE(shown.lines[i].startMs, old.lines[i].startMs);
    QCOMPARE(shown.countIns.size(), old.countIns.size());
    cdg::CdgDecoder decoder;
    const QByteArray cdg = filesAfter[base + ".cdg"];
    decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
    QCOMPARE(decoder.trailingBytes(), std::size_t(0));
    // Exported under the new name, with the new tags.
    QTemporaryDir laptop;
    const QList<ExportOutcome> exported = exportSongs(
        {ExportSong{renamed.mp3Path, renamed.cdgPath, after.lyrics.title, after.lyrics.artist,
                    QDir(renamed.folder).filePath(base + ".fkslyrics"), QString::fromLatin1(after.sourceSha256.toHex())}},
        laptop.path());
    QCOMPARE(exported.first().status, ExportOutcome::Status::Written);
    QCOMPARE(everything(laptop.path()), (QStringList{base + ".cdg", base + ".fkslyrics", base + ".mp3"}));
    QCOMPARE(readId3Tags(QDir(laptop.path()).filePath(base + ".mp3")).title, QStringLiteral("Tar and Cement"));

    // Which song it is: given when saved, kept when renamed; another song
    // from the same recording, made the same second, is another song.
    QVERIFY(!before.songId.isEmpty());
    QCOMPARE(after.songId, before.songId);
    QCOMPARE(songIdentity(after), before.songId);
    {
        KaraokeProject twin = before;
        twin.songId.clear();
        SavedSong twinSaved;
        QVERIFY(saveNewSong(twin, QDir(renamed.folder).filePath(after.instrumentalFile), songs, &twinSaved, &error));
        KaraokeProject twinNow;
        QVERIFY(loadProject(twinSaved.projectPath, &twinNow, &error));
        QCOMPARE(twinNow.created, before.created);
        QVERIFY(!twinNow.songId.isEmpty() && twinNow.songId != before.songId);
        // A song saved before songs had one: renamed, it keeps the one worked
        // out for it (what was exported before is still known to be it).
        QJsonObject json = QJsonDocument::fromJson(readAll(twinSaved.projectPath)).object();
        json.remove(QStringLiteral("songId"));
        QVERIFY(testmedia::writeFile(twinSaved.projectPath, QJsonDocument(json).toJson()));
        KaraokeProject older;
        QVERIFY(loadProject(twinSaved.projectPath, &older, &error));
        const QString worked = songIdentity(older);
        QVERIFY(!worked.isEmpty());
        SavedSong olderRenamed;
        QVERIFY2(renameSavedSong(twinSaved.projectPath, QStringLiteral("Twin"), QStringLiteral("Joe Dolan"),
                                 &olderRenamed, &error),
                 qPrintable(error));
        KaraokeProject olderNow;
        QVERIFY(loadProject(olderRenamed.projectPath, &olderNow, &error));
        QCOMPARE(olderNow.songId, worked);
        QVERIFY(QDir(olderRenamed.folder).removeRecursively());
    }

    // Another song has the name: the next free one, and that song untouched.
    const auto other = makeSong(work.filePath(QStringLiteral("two")), QStringLiteral("Song"), QStringLiteral("Other"), 6);
    const SavedSong taken = saveRichSong(other, songs, nullptr);
    const QMap<QString, QByteArray> takenFiles = songFiles(taken.folder);
    SavedSong numbered;
    QVERIFY2(renameSavedSong(renamed.projectPath, QStringLiteral("Song"), QStringLiteral("Other"), &numbered, &error),
             qPrintable(error));
    QCOMPARE(QFileInfo(numbered.folder).fileName(), QStringLiteral("Other - Song (2)"));
    QVERIFY(numbered.note.contains(QStringLiteral("Other - Song (2)")));
    QCOMPARE(songFiles(taken.folder), takenFiles);
    QVERIFY(QFileInfo::exists(QDir(numbered.folder).filePath(QStringLiteral("Other - Song (2).voice.mp3"))));
    // Written differently only (capitals): its own name, one folder.
    SavedSong recased;
    QVERIFY2(renameSavedSong(numbered.projectPath, QStringLiteral("SONG (2)"), QStringLiteral("other"), &recased, &error),
             qPrintable(error));
    QCOMPARE(QFileInfo(recased.folder).fileName(), QStringLiteral("other - SONG (2)"));
    QCOMPARE(savedSongProjects(songs).size(), 2);
    QVERIFY(QDir(songs).entryList(QDir::Dirs | QDir::NoDotAndDotDot).contains(QStringLiteral("other - SONG (2)")));
    // The same name: the tags change, the names stay.
    SavedSong same;
    QVERIFY2(renameSavedSong(recased.projectPath, QStringLiteral("SONG  (2)"), QStringLiteral("other"), &same, &error),
             qPrintable(error));
    QCOMPARE(same.folder, recased.folder);
    // No title: refused, nothing changed.
    const QMap<QString, QByteArray> kept = songFiles(same.folder);
    QVERIFY(!renameSavedSong(same.projectPath, QStringLiteral("  "), QStringLiteral("x"), nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("title")));
    QCOMPARE(songFiles(same.folder), kept);
#ifndef Q_OS_WIN
    // The song cannot be moved (as when in use): nothing changed, nothing left over.
    QVERIFY(QFile::setPermissions(songs, QFile::ReadOwner | QFile::ExeOwner));
    error.clear();
    QVERIFY(!renameSavedSong(same.projectPath, QStringLiteral("Elsewhere"), QStringLiteral("x"), nullptr, &error));
    QVERIFY(QFile::setPermissions(songs, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QVERIFY2(error.contains(QStringLiteral("not changed")), qPrintable(error));
    QCOMPARE(songFiles(same.folder), kept);
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(QDir(QDir(songs).filePath(QStringLiteral(".fks-maker/previous")))
                 .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
             QStringList());
#endif
    QCOMPARE(readAll(song.mp3Path), sourceBefore);  // the music it was made from: only read
}

void TestSongMakerExport::theOriginalKeyIsANoteAboutTheSong()
{
    // In the project as written ("F#m"), read back in any spelling, left
    // unset when it cannot be read (the song still opens); absent: unset.
    KaraokeProject p;
    p.lyrics.title = QStringLiteral("T");
    p.lyrics.durationMs = 1000;
    p.originalKey = 18;  // F# minor
    QJsonObject json = QJsonDocument::fromJson(projectToJson(p)).object();
    QCOMPARE(json.value(QStringLiteral("originalKey")).toString(), QStringLiteral("F#m"));
    KaraokeProject back;
    QString error;
    QVERIFY2(projectFromJson(projectToJson(p), &back, &error), qPrintable(error));
    QCOMPARE(back.originalKey, 18);
    json.insert(QStringLiteral("originalKey"), QStringLiteral("Gb minor"));
    QVERIFY(projectFromJson(QJsonDocument(json).toJson(), &back, &error));
    QCOMPARE(back.originalKey, 18);
    json.insert(QStringLiteral("originalKey"), QStringLiteral("8B"));
    QVERIFY2(projectFromJson(QJsonDocument(json).toJson(), &back, &error), qPrintable(error));
    QCOMPARE(back.originalKey, -1);
    json.remove(QStringLiteral("originalKey"));
    QVERIFY(projectFromJson(QJsonDocument(json).toJson(), &back, &error));
    QCOMPARE(back.originalKey, -1);
    p.originalKey = -1;
    QVERIFY(!QJsonDocument::fromJson(projectToJson(p)).object().contains(QStringLiteral("originalKey")));

    // A saved song given a key by Edit Song Details: only the key changes -
    // its name, music, voice, opening, words and every time stay as they are
    // (nothing is made or worked out again).
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Tar and Cement"),
                               QStringLiteral("Joe Dolan"), 6);
    const QString songs = data.filePath(QStringLiteral("My Karaoke Songs"));
    KaraokeProject before;
    const SavedSong saved = saveRichSong(song, songs, &before);
    QCOMPARE(before.originalKey, -1);
    QVERIFY(parseId3v2(readAll(saved.mp3Path)).initialKey.isEmpty());
    const QMap<QString, QByteArray> filesBefore = songFiles(saved.folder);
    SavedSong keyed;
    QVERIFY2(editSavedSongDetails(saved.projectPath, SongDetails{QStringLiteral("Tar and Cement"),
                                                                  QStringLiteral("Joe Dolan"), 3},  // Eb
                                  &keyed, &error),
             qPrintable(error));
    QCOMPARE(keyed.projectPath, saved.projectPath);
    KaraokeProject after;
    QVERIFY(loadProject(keyed.projectPath, &after, &error));
    QCOMPARE(after.originalKey, 3);
    QCOMPARE(after.formerNames, QStringList());
    {
        KaraokeProject a = after;
        a.originalKey = before.originalKey;
        a.modified = before.modified;
        QCOMPARE(QString::fromUtf8(projectToJson(a)), QString::fromUtf8(projectToJson(before)));
    }
    const QMap<QString, QByteArray> filesAfter = songFiles(keyed.folder);
    QCOMPARE(filesAfter.keys(), filesBefore.keys());
    for (auto it = filesBefore.begin(); it != filesBefore.end(); ++it) {
        if (it.key().endsWith(QStringLiteral(".mp3")))
            QCOMPARE(mp3Audio(filesAfter.value(it.key())), mp3Audio(it.value()));
        else if (it.key().endsWith(QStringLiteral(".cdg")))
            QCOMPARE(filesAfter.value(it.key()), it.value());  // (the key is not on screen)
    }
    // The MP3's key frame, standard spelling; the modern lyrics too.
    const Id3Tags tags = parseId3v2(readAll(keyed.mp3Path));
    QCOMPARE(tags.initialKey, QStringLiteral("Eb"));
    QCOMPARE(tags.title, QStringLiteral("Tar and Cement"));
    QVERIFY(!tags.madeBySongMaker);  // (a saved song is not in the library)
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(keyed.mp3Path, &modern, &why), qPrintable(why));
    QCOMPARE(modern.originalKey, QStringLiteral("Eb"));
    QCOMPARE(modern.lines.size(), 2);

    // Exported: the key, and which song it is - the library trusts it.
    QTemporaryDir drive;
    ExportSong out{keyed.mp3Path, keyed.cdgPath, after.lyrics.title, after.lyrics.artist,
                   QFileInfo(keyed.mp3Path).dir().filePath(QFileInfo(keyed.mp3Path).completeBaseName()
                                                           + QStringLiteral(".fkslyrics")),
                   QString::fromLatin1(after.sourceSha256.toHex()), after.formerNames, songIdentity(after),
                   originalKeyName(after)};
    const QList<ExportOutcome> exported = exportSongs({out}, drive.path());
    QCOMPARE(exported.size(), 1);
    QVERIFY2(exported[0].status == ExportOutcome::Status::Written, qPrintable(exported[0].detail));
    const QString exportedMp3 = exported[0].mp3Path;
    QCOMPARE(QFileInfo(exportedMp3).fileName(), QStringLiteral("Joe Dolan - Tar and Cement.mp3"));
    const Id3Tags exportedTags = parseId3v2(readAll(exportedMp3));
    QCOMPARE(exportedTags.initialKey, QStringLiteral("Eb"));
    QVERIFY(exportedTags.madeBySongMaker);
    QCOMPARE(songKeyFromTags(exportedTags), 3);
    QVERIFY2(lyrics::loadFor(exportedMp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.originalKey, QStringLiteral("Eb"));
    QCOMPARE(exportSongs({out}, drive.path())[0].status, ExportOutcome::Status::AlreadyThere);
    // The key changed after: exported again, the MP3 says the new one (the
    // same sound), and then it is up to date.
    QVERIFY2(editSavedSongDetails(keyed.projectPath, SongDetails{after.lyrics.title, after.lyrics.artist, 4},
                                  &keyed, &error),
             qPrintable(error));
    out.originalKey = QStringLiteral("E");
    QCOMPARE(changedSinceExported({out}, drive.path()).size(), 1);
    QTemporaryDir keptCopies;
    QList<ExportOutcome> again = exportSongs({out}, drive.path(), ExportOptions{true, keptCopies.path()});
    QVERIFY2(again[0].status == ExportOutcome::Status::Updated, qPrintable(again[0].detail));
    QCOMPARE(parseId3v2(readAll(exportedMp3)).initialKey, QStringLiteral("E"));
    QCOMPARE(songKeyFromTags(parseId3v2(readAll(exportedMp3))), 4);
    QCOMPARE(mp3Audio(readAll(exportedMp3)), mp3Audio(readAll(keyed.mp3Path)));
    QVERIFY2(lyrics::loadFor(exportedMp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.originalKey, QStringLiteral("E"));
    QCOMPARE(exportSongs({out}, drive.path())[0].status, ExportOutcome::Status::AlreadyThere);
    QVERIFY(loadProject(keyed.projectPath, &after, &error));

    // Taken off again: no key frame, none in the lyrics; still nothing else.
    QVERIFY2(editSavedSongDetails(keyed.projectPath, SongDetails{after.lyrics.title, after.lyrics.artist, -1},
                                  &keyed, &error),
             qPrintable(error));
    QVERIFY(parseId3v2(readAll(keyed.mp3Path)).initialKey.isEmpty());
    QVERIFY2(lyrics::loadFor(keyed.mp3Path, &modern, &why), qPrintable(why));
    QVERIFY(modern.originalKey.isEmpty());
    QVERIFY(loadProject(keyed.projectPath, &after, &error));
    QCOMPARE(after.originalKey, -1);
    QCOMPARE(mp3Audio(readAll(keyed.mp3Path)), mp3Audio(filesBefore.value(QFileInfo(keyed.mp3Path).fileName())));
    // Renamed, the key is kept.
    QVERIFY2(editSavedSongDetails(keyed.projectPath, SongDetails{after.lyrics.title, after.lyrics.artist, 21},
                                  &keyed, &error),
             qPrintable(error));
    SavedSong renamed;
    QVERIFY2(renameSavedSong(keyed.projectPath, QStringLiteral("Tar & Cement"), QStringLiteral("Joe Dolan"), &renamed,
                             &error),
             qPrintable(error));
    QVERIFY(loadProject(renamed.projectPath, &after, &error));
    QCOMPARE(after.originalKey, 21);  // A minor
    QCOMPARE(parseId3v2(readAll(renamed.mp3Path)).initialKey, QStringLiteral("Am"));
    // Nothing worked out again: a part found automatically that would not be
    // found now is kept exactly as it was.
    after.sections.append(SongSection{QStringLiteral("verse"), QStringLiteral("Kept"), 1000, 1500, false});
    QVERIFY(testmedia::writeFile(renamed.projectPath, projectToJson(after)));
    QVERIFY2(editSavedSongDetails(renamed.projectPath, SongDetails{after.lyrics.title, after.lyrics.artist, 4},
                                  &renamed, &error),
             qPrintable(error));
    KaraokeProject kept;
    QVERIFY(loadProject(renamed.projectPath, &kept, &error));
    QCOMPARE(kept.originalKey, 4);
    QCOMPARE(kept.sections.size(), after.sections.size());
    QCOMPARE(kept.sections.last().label, QStringLiteral("Kept"));

    // A song that never had its opening (saved before openings): given a key,
    // its MP3 is kept exactly as it is - no opening is made.
    {
        KaraokeProject plain = before;
        plain.fksIntro = false;
        plain.lyrics.title = QStringLiteral("No Opening");
        plain.songId.clear();
        SavedSong plainSaved;
        QVERIFY2(saveNewSong(plain, song.mp3Path, songs, &plainSaved, &error, song.mp3Path), qPrintable(error));
        QJsonObject project = QJsonDocument::fromJson(readAll(plainSaved.projectPath)).object();
        project.remove(QStringLiteral("fksIntro"));  // (as old projects: an opening wanted, none made yet)
        QVERIFY(testmedia::writeFile(plainSaved.projectPath, QJsonDocument(project).toJson()));
        const QByteArray played = readAll(plainSaved.mp3Path);
        SavedSong plainKeyed;
        QVERIFY2(editSavedSongDetails(plainSaved.projectPath,
                                      SongDetails{QStringLiteral("No Opening"), QStringLiteral("Joe Dolan"), 7},
                                      &plainKeyed, &error),
                 qPrintable(error));
        QCOMPARE(mp3Audio(readAll(plainKeyed.mp3Path)), mp3Audio(played));
        KaraokeProject now;
        QVERIFY(loadProject(plainKeyed.projectPath, &now, &error));
        QVERIFY(now.fksIntro);
        QCOMPARE(now.introMadeMs, 0);
        QCOMPARE(now.instrumentalFile, playedMp3File(now));
        QCOMPARE(now.originalKey, 7);
        QVERIFY(!QFileInfo::exists(QFileInfo(plainKeyed.mp3Path).dir().filePath(
            QStringLiteral("Joe Dolan - No Opening.instrumental.mp3"))));
    }

    // Read from ID3v2.2 (TKE, TXX) and from v2.3 frames in a group.
    {
        const auto v22frame = [](const QByteArray& id, const QByteArray& body) {
            const int n = int(body.size());
            return id + char((n >> 16) & 0xff) + char((n >> 8) & 0xff) + char(n & 0xff) + body;
        };
        const QByteArray frames = v22frame("TKE", QByteArray("\0Bbm", 4))
            + v22frame("TXX", QByteArray("\0FKS Song\0abc", 14));
        const int n = int(frames.size());
        const QByteArray v22 = QByteArray("ID3\x02\0\0", 6) + char((n >> 21) & 0x7f) + char((n >> 14) & 0x7f)
            + char((n >> 7) & 0x7f) + char(n & 0x7f) + frames;
        const Id3Tags read = parseId3v2(v22);
        QCOMPARE(read.initialKey, QStringLiteral("Bbm"));
        QVERIFY(read.madeBySongMaker);
        QCOMPARE(songKeyFromTags(read), 22);
        const auto v23frame = [](const QByteArray& id, const QByteArray& body) {
            const int size = int(body.size()) + 1;  // the group byte
            return id + char((size >> 24) & 0xff) + char((size >> 16) & 0xff) + char((size >> 8) & 0xff)
                + char(size & 0xff) + char(0) + char(0x20) + char(7) + body;
        };
        const QByteArray grouped = v23frame("TKEY", QByteArray("\0D", 2))
            + v23frame("TXXX", QByteArray("\0FKS Song\0abc", 14));
        const int m = int(grouped.size());
        const QByteArray v23 = QByteArray("ID3\x03\0\0", 6) + char((m >> 21) & 0x7f) + char((m >> 14) & 0x7f)
            + char((m >> 7) & 0x7f) + char(m & 0x7f) + grouped;
        QCOMPARE(songKeyFromTags(parseId3v2(v23)), 2);
    }

    // Key frames from other programs: not taken for the song's key.
    Id3Tags other;
    other.initialKey = QStringLiteral("Am");
    QCOMPARE(songKeyFromTags(other), -1);
    other.madeBySongMaker = true;
    QCOMPARE(songKeyFromTags(other), 21);
    other.initialKey = QStringLiteral("8B");
    QCOMPARE(songKeyFromTags(other), -1);
}

void TestSongMakerExport::aRenameStoppedAnywhereLeavesOneWholeSong()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Old Title"), QStringLiteral("Band"), 6);
    const QString songs = data.filePath(QStringLiteral("My Karaoke Songs"));
    QDir dir(songs);
    const QString oldName = QStringLiteral("Band - Old Title");
    const QString newName = QStringLiteral("Band - New Title");
    const QString previous = QStringLiteral(".fks-maker/previous/") + oldName;
    const QString journal = QStringLiteral(".fks-maker/renaming/") + oldName;
    const auto writeJournal = [&](const QByteArray& projectSha) {
        dir.mkpath(QStringLiteral(".fks-maker/renaming"));
        QFile note(dir.filePath(journal));
        return note.open(QIODevice::WriteOnly) && note.write(newName.toUtf8() + '\n' + projectSha + '\n') > 0;
    };
    const auto leftOver = [&] {
        return QDir(dir.filePath(QStringLiteral(".fks-maker/previous")))
                   .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)
               + QDir(dir.filePath(QStringLiteral(".fks-maker/renaming")))
                     .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)
               + QDir(dir.filePath(QStringLiteral(".fks-maker"))).entryList({QStringLiteral("saving-*")}, QDir::Dirs);
    };
    const auto putAside = [&](const QMap<QString, QByteArray>& files) {
        if (!dir.mkpath(previous))
            return false;
        for (auto it = files.begin(); it != files.end(); ++it)
            if (!testmedia::writeFile(dir.filePath(previous + QLatin1Char('/') + it.key()), it.value()))
                return false;
        return true;
    };
    const SavedSong saved = saveRichSong(song, songs, nullptr);
    const QMap<QString, QByteArray> original = songFiles(saved.folder);
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/previous")));
    const QByteArray someSha(64, 'a');

    // 1. Stopped after the note, before the song was moved aside.
    QVERIFY(writeJournal(someSha));
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/saving-a1")));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{saved.projectPath});
    QCOMPARE(songFiles(saved.folder), original);
    QCOMPARE(leftOver(), QStringList());

    // 2. Stopped with the song moved aside, the new one not yet in place:
    //    the old one comes back (the new one, unfinished, goes).
    QVERIFY(writeJournal(someSha));
    QVERIFY(dir.rename(oldName, previous));
    QVERIFY(dir.mkpath(QStringLiteral(".fks-maker/saving-b2")));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{saved.projectPath});
    QCOMPARE(songFiles(saved.folder), original);
    QCOMPARE(leftOver(), QStringList());

    // 3. Another song under the new name (not the one written): not taken
    //    for it; the old one comes back, the other is left alone.
    const auto other = makeSong(work.filePath(QStringLiteral("two")), QStringLiteral("New Title"), QStringLiteral("Band"), 6);
    const SavedSong stranger = saveRichSong(other, songs, nullptr);
    QCOMPARE(QFileInfo(stranger.folder).fileName(), newName);
    const QMap<QString, QByteArray> strangerFiles = songFiles(stranger.folder);
    QVERIFY(writeJournal(someSha));
    QVERIFY(dir.rename(oldName, previous));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(songFiles(saved.folder), original);
    QCOMPARE(songFiles(stranger.folder), strangerFiles);
    QCOMPARE(leftOver(), QStringList());

    // 4. Another song took the old name meanwhile: the old version is not put
    //    over it, nor removed - kept aside, and said.
    QVERIFY(writeJournal(someSha));
    QVERIFY(dir.rename(oldName, previous));
    QVERIFY(dir.mkpath(oldName + QStringLiteral("/x")));
    QStringList problems = recoverSongsFolder(songs);
    QCOMPARE(problems.size(), 1);
    QVERIFY(problems.first().contains(QStringLiteral("another song has its name")));
    QCOMPARE(songFiles(dir.filePath(previous)), original);
    QVERIFY(QDir(dir.filePath(oldName)).removeRecursively());
    QVERIFY(recoverSongsFolder(songs).isEmpty());  // (its name free again: put back)
    QCOMPARE(songFiles(saved.folder), original);
    QCOMPARE(leftOver(), QStringList());
    QVERIFY(QDir(stranger.folder).removeRecursively());

    // 5. Stopped with the new one in place, the old one not yet removed:
    //    the new one is kept, the old one goes.
    SavedSong renamed;
    QString error;
    QVERIFY2(renameSavedSong(saved.projectPath, QStringLiteral("New Title"), QStringLiteral("Band"), &renamed, &error),
             qPrintable(error));
    QCOMPARE(leftOver(), QStringList());
    const QByteArray renamedSha = fileSha256(renamed.projectPath).toHex();
    QVERIFY(putAside(original));
    QVERIFY(writeJournal(renamedSha));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{renamed.projectPath});
    QVERIFY(!dir.exists(oldName));
    QCOMPARE(leftOver(), QStringList());
#ifndef Q_OS_WIN
    // 6. ...and the old one cannot be removed yet (held, as on Windows): the
    //    note stays, and it goes the next time.
    QVERIFY(putAside(original));
    QVERIFY(writeJournal(renamedSha));
    QVERIFY(QFile::setPermissions(dir.filePath(previous), QFile::ReadOwner | QFile::ExeOwner));
    QCOMPARE(recoverSongsFolder(songs).size(), 1);
    QVERIFY(QFileInfo::exists(dir.filePath(journal)));
    QVERIFY(QFile::setPermissions(dir.filePath(previous), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{renamed.projectPath});
    QCOMPARE(leftOver(), QStringList());
#endif
    QByteArray backSha = renamedSha;
#ifndef Q_OS_WIN
    // 7. Done but not yet marked so, the old version held: the recovery
    //    marks it done; meanwhile (not marked) no song is changed.
    QVERIFY(putAside(original));
    QVERIFY(writeJournal(renamedSha));
    QVERIFY(!renameSavedSong(renamed.projectPath, QStringLiteral("Too Soon"), QStringLiteral("Band"), nullptr, &error));
    QVERIFY2(error.contains(QStringLiteral("not finished")), qPrintable(error));
    QCOMPARE(savedSongProjects(songs), QStringList{renamed.projectPath});
    QVERIFY(QFile::setPermissions(dir.filePath(previous), QFile::ReadOwner | QFile::ExeOwner));
    QCOMPARE(recoverSongsFolder(songs).size(), 1);
    QVERIFY(QFile::setPermissions(dir.filePath(previous), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QVERIFY(readAll(dir.filePath(journal)).endsWith("done\n"));
    SavedSong between;
    QVERIFY2(renameSavedSong(renamed.projectPath, QStringLiteral("Between"), QStringLiteral("Band"), &between, &error),
             qPrintable(error));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{between.projectPath});
    QCOMPARE(leftOver(), QStringList());
    QVERIFY2(renameSavedSong(between.projectPath, QStringLiteral("New Title"), QStringLiteral("Band"), &renamed, &error),
             qPrintable(error));
    backSha = fileSha256(renamed.projectPath).toHex();
#endif

    // 8. Done (marked), the old version still held, and the song renamed
    //    again meanwhile: the first rename is never undone.
    QVERIFY(putAside(original));
    QVERIFY(writeJournal(backSha + "\ndone"));
    SavedSong again;
    QVERIFY2(renameSavedSong(renamed.projectPath, QStringLiteral("Third Title"), QStringLiteral("Band"), &again, &error),
             qPrintable(error));
    QVERIFY(recoverSongsFolder(songs).isEmpty());
    QCOMPARE(savedSongProjects(songs), QStringList{again.projectPath});
    QCOMPARE(leftOver(), QStringList());
    KaraokeProject now;
    QVERIFY(loadProject(again.projectPath, &now, &error));
    QCOMPARE(now.lyrics.title, QStringLiteral("Third Title"));
#ifndef Q_OS_WIN
    QCOMPARE(now.formerNames, (QStringList{oldName, QStringLiteral("Band - Between"), newName}));
#else
    QCOMPARE(now.formerNames, (QStringList{oldName, newName}));  // (case 7 not run here)
#endif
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
        // Times as the player meets them: moved later by the MP3's delay
        // and the FKS opening.
        QCOMPARE(player->modernLyrics()->lines[0].startMs, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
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
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(mp3Audio(readAll(folder.filePath(loaded.instrumentalFile))), mp3Audio(againBefore));
    QCOMPARE(loaded.introMadeFrom, musicSha256(again.mp3Path));  // the opening was made again for it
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
        a.introMadeFrom = b.introMadeFrom;
        a.introMadeMs = b.introMadeMs;
        a.songId = b.songId;  // (given when first saved)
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
    // Played: every time (count-in dots and entrances, the break, the beat
    // anchors, lines and words) moved by the opening exactly once, on top of
    // the MP3's 26 ms; the project keeps the music's own times.
    const auto movedOnce = [&](qint64 by) {
        lyrics::ModernLyrics shown;
        QString whyNot;
        if (!lyrics::loadFor(saved.mp3Path, &shown, &whyNot))
            return QStringLiteral("not loaded: ") + whyNot;
        KaraokeProject now;
        if (!loadProject(saved.projectPath, &now, &whyNot))
            return QStringLiteral("project: ") + whyNot;
        const lyrics::ModernLyrics plain = modernLyricsFor(now, shown.audioSha256, shown.audioFile);
        if (shown.introMs != by || plain.lines.size() != shown.lines.size()
            || plain.countIns.size() != shown.countIns.size() || plain.sections.size() != shown.sections.size()
            || plain.timing.anchors.size() != shown.timing.anchors.size() || plain.countIns.isEmpty()
            || plain.sections.isEmpty() || plain.timing.anchors.size() < 2)
            return QStringLiteral("not the same things");
        if (plain.lines[0].startMs != now.lyrics.lines[0].startMs + kMp3LyricsOffsetMs)
            return QStringLiteral("the MP3's own delay");
        for (int i = 0; i < plain.lines.size(); ++i) {
            if (shown.lines[i].startMs != plain.lines[i].startMs + by || shown.lines[i].endMs != plain.lines[i].endMs + by)
                return QStringLiteral("line %1").arg(i);
            for (int w = 0; w < plain.lines[i].words.size(); ++w)
                if (shown.lines[i].words[w].startMs != plain.lines[i].words[w].startMs + by)
                    return QStringLiteral("word %1 of line %2").arg(w).arg(i);
        }
        for (int i = 0; i < plain.countIns.size(); ++i) {
            if (shown.countIns[i].entranceMs != plain.countIns[i].entranceMs + by
                || shown.countIns[i].beatsMs.size() != plain.countIns[i].beatsMs.size())
                return QStringLiteral("count-in %1").arg(i);
            for (int d = 0; d < plain.countIns[i].beatsMs.size(); ++d)
                if (shown.countIns[i].beatsMs[d] != plain.countIns[i].beatsMs[d] + by)
                    return QStringLiteral("dot %1 of count-in %2").arg(d).arg(i);
        }
        for (int i = 0; i < plain.sections.size(); ++i)
            if (shown.sections[i].startMs != plain.sections[i].startMs + by
                || shown.sections[i].endMs != plain.sections[i].endMs + by)
                return QStringLiteral("section %1").arg(i);
        for (int i = 0; i < plain.timing.anchors.size(); ++i)
            if (shown.timing.anchors[i].ms != plain.timing.anchors[i].ms + by
                || shown.timing.anchors[i].beat != plain.timing.anchors[i].beat)
                return QStringLiteral("anchor %1").arg(i);
        return QString();
    };
    QString moved = movedOnce(lyrics::kFksIntroMs);
    QVERIFY2(moved.isEmpty(), qPrintable(moved));
    // Saved again unchanged (the MP3 with the opening kept): still the same,
    // and moved still only once.
    QVERIFY2(updateSavedSong(reopened, saved.projectPath, &error), qPrintable(error));
    KaraokeProject again;
    QVERIFY(loadProject(saved.projectPath, &again, &error));
    QVERIFY(same(again, project));
    moved = movedOnce(lyrics::kFksIntroMs);
    QVERIFY2(moved.isEmpty(), qPrintable(moved));
    // Without the opening: only the MP3's own 26 ms.
    again.fksIntro = false;
    QVERIFY2(updateSavedSong(again, saved.projectPath, &error), qPrintable(error));
    moved = movedOnce(0);
    QVERIFY2(moved.isEmpty(), qPrintable(moved));
    QVERIFY(loadProject(saved.projectPath, &again, &error));
    again.fksIntro = true;
    QVERIFY(same(again, project));
    QCOMPARE(readAll(song.mp3Path), sourceBefore);  // the music it was made from: only read
}

namespace {

// 16-bit stereo 44.1 kHz silence with a short loud click at each given
// sample (both channels).
QByteArray clickWav(int seconds, const QList<int>& clicks)
{
    const int rate = 44100;
    QByteArray pcm(qsizetype(seconds) * rate * 4, '\0');
    for (const int at : clicks) {
        for (int i = at; i < at + 200; ++i) {
            qToLittleEndian<qint16>(26000, pcm.data() + qsizetype(i) * 4);
            qToLittleEndian<qint16>(26000, pcm.data() + qsizetype(i) * 4 + 2);
        }
    }
    QByteArray header("RIFF");
    const auto le32 = [&header](quint32 v) { char b[4]; qToLittleEndian(v, b); header.append(b, 4); };
    const auto le16 = [&header](quint16 v) { char b[2]; qToLittleEndian(v, b); header.append(b, 2); };
    le32(quint32(36 + pcm.size()));
    header.append("WAVEfmt ");
    le32(16); le16(1); le16(2); le32(rate); le32(rate * 4); le16(4); le16(16);
    header.append("data");
    le32(quint32(pcm.size()));
    return header + pcm;
}

// The left channel of an MP3, decoded the way the player decodes it.
QList<qint16> decodedLeft(const QString& mp3)
{
    QTemporaryDir dir;
    const QString wav = dir.filePath(QStringLiteral("decoded.wav"));
    QString error;
    if (!convertAudio(mp3, wav, AudioTarget::Wav44kStereo, &error))
        qFatal("decode failed: %s", qPrintable(error));
    const QByteArray bytes = readAll(wav);
    const qsizetype data = bytes.indexOf("data") + 8;
    QList<qint16> left;
    for (qsizetype i = data; i + 4 <= bytes.size(); i += 4)
        left.append(qFromLittleEndian<qint16>(bytes.constData() + i));
    return left;
}

qsizetype firstLoud(const QList<qint16>& pcm, qsizetype from = 0)
{
    for (qsizetype i = from; i < pcm.size(); ++i) {
        if (qAbs(pcm[i]) > 12000)
            return i;
    }
    return -1;
}

// The lag (within lo..hi) at which `b` best matches `a` moved later.
qsizetype bestLag(const QList<qint16>& a, const QList<qint16>& b, qsizetype lo, qsizetype hi)
{
    qsizetype best = lo;
    double bestScore = -1e300;
    for (qsizetype lag = lo; lag <= hi; ++lag) {
        double score = 0;
        for (qsizetype i = 0; i < a.size() && i + lag < b.size(); ++i)
            score += double(a[i]) * double(b[i + lag]);
        if (score > bestScore) {
            bestScore = score;
            best = lag;
        }
    }
    return best;
}

KaraokeProject clickProject()
{
    KaraokeProject project;
    project.lyrics.title = QStringLiteral("Click Song");
    project.lyrics.artist = QStringLiteral("Test Singers");
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = linesFromText(QStringLiteral("first words\nlast words"));
    project.lyrics.lines[0].startMs = 1000;  // the first click
    project.lyrics.lines[0].endMs = 2000;
    project.lyrics.lines[1].startMs = 4500;
    project.lyrics.lines[1].endMs = 5000;    // the last word ends at the second click
    QString error;
    if (!completeTimes(project.lyrics, &error))
        qFatal("%s", qPrintable(error));
    return project;
}

} // namespace

void TestSongMakerExport::theOpeningIsExactlyItsLengthOfSilence()
{
    // Clicks at exactly 1.000 s and 5.000 s of the music, made into an MP3
    // as the Song Maker makes its music; the song saved with the opening.
    QTemporaryDir dir;
    const QString wav = dir.filePath(QStringLiteral("clicks.wav"));
    QVERIFY(testmedia::writeFile(wav, clickWav(6, {44100, 5 * 44100})));
    const QString music = dir.filePath(QStringLiteral("music.mp3"));
    QString error;
    QVERIFY2(convertAudio(wav, music, AudioTarget::Mp3, &error), qPrintable(error));
    const QByteArray musicBefore = readAll(music);
    const KaraokeProject project = clickProject();
    SavedSong saved;
    QVERIFY2(saveNewSong(project, music, dir.filePath(QStringLiteral("songs")), &saved, &error), qPrintable(error));
    QCOMPARE(readAll(music), musicBefore);  // only read

    // Decoded as the player decodes it: exactly kFksIntroSamples later, and
    // nothing at all before the opening ends.
    const QList<qint16> before = decodedLeft(music);
    const QList<qint16> after = decodedLeft(saved.mp3Path);
    qint16 loudest = 0;
    for (qsizetype i = 0; i < lyrics::kFksIntroSamples; ++i)
        loudest = std::max<qint16>(loudest, qint16(qAbs(after[i])));
    QVERIFY2(loudest <= 2, "the opening is not silent");
    const qsizetype firstClick = firstLoud(after);
    QCOMPARE(bestLag(before, after, lyrics::kFksIntroSamples - 40, lyrics::kFksIntroSamples + 40),
             qsizetype(lyrics::kFksIntroSamples));
    const qsizetype lastClick = firstLoud(after, firstClick + 44100);
    QCOMPARE(firstClick - firstLoud(before), qsizetype(lyrics::kFksIntroSamples));
    QCOMPARE(lastClick - firstLoud(before, firstLoud(before) + 44100), qsizetype(lyrics::kFksIntroSamples));
    QVERIFY(qAbs(double(after.size() - before.size())) < 2 * 1152 + lyrics::kFksIntroSamples);
    QVERIFY(after.size() - before.size() > lyrics::kFksIntroSamples - 2 * 1152);
    const double firstMs = firstClick * 1000.0 / 44100;
    const double lastMs = lastClick * 1000.0 / 44100;
    qInfo("clicks heard at %.2f ms and %.2f ms of the song with the opening", firstMs, lastMs);

    // The modern lyrics: the first word starts, and the last word ends, just
    // as its click is heard (never before; within the MP3 delay rounding).
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.introMs, lyrics::kFksIntroMs);
    QCOMPARE(shown.intro, QString::fromLatin1(lyrics::kFksIntroStyle));
    const qint64 firstWord = shown.lines.first().words.first().startMs;
    const qint64 lastWordEnd = shown.lines.last().words.last().endMs;
    QCOMPARE(firstWord, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(lastWordEnd, 5000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QVERIFY2(double(firstWord) >= firstMs && double(firstWord) - firstMs < 2.0, "first word out of step");
    QVERIFY2(double(lastWordEnd) >= lastMs && double(lastWordEnd) - lastMs < 2.0, "last word out of step");
    QVERIFY(shown.durationMs >= 6000 + lyrics::kFksIntroMs);

    // The CD+G: the opening (logo up, then black) before kFksIntroMs, then
    // the song's screen; the first word is not coloured before its click.
    cdg::CdgDecoder cdg;
    const QByteArray cdgBytes = readAll(saved.cdgPath);
    cdg.setData(std::vector<std::uint8_t>(cdgBytes.begin(), cdgBytes.end()));
    QCOMPARE(cdg.trailingBytes(), std::size_t(0));
    cdg.advanceTo(lyrics::kFksIntroMs / 2);
    int lit = 0;
    for (int y = 0; y < cdg::CdgDecoder::kHeight; ++y)
        for (int x = 0; x < cdg::CdgDecoder::kWidth; ++x)
            lit += (cdg.paletteColor(cdg.pixel(x, y)) & 0xFFFFFF) != 0;
    QVERIFY2(lit > 500, "the logo is not shown during the opening");
    cdg.advanceTo(lyrics::kFksIntroMs - 10);
    for (int i = 0; i < 16; ++i)
        QCOMPARE(cdg.paletteColor(i) & 0xFFFFFF, 0u);  // faded to black before the music
    QCOMPARE(cdg.skippedInstructions(), std::size_t(0));
    const auto sungPixels = [&cdg] {
        int n = 0;
        for (int y = 0; y < cdg::CdgDecoder::kHeight; ++y)
            for (int x = 0; x < cdg::CdgDecoder::kWidth; ++x)
                n += cdg.pixel(x, y) == 2;
        return n;
    };
    cdg.advanceTo(firstWord - 1);
    QCOMPARE(sungPixels(), 0);
    cdg.advanceTo(firstWord + 600);
    QVERIFY(sungPixels() > 0);

    // The project keeps the music's own times; the music is kept as it was.
    KaraokeProject reopened;
    QVERIFY(loadProject(saved.projectPath, &reopened, &error));
    QCOMPARE(reopened.lyrics.lines[0].startMs, qint64(1000));
    QCOMPARE(reopened.lyrics.lines[1].endMs, qint64(5000));
    QVERIFY(reopened.fksIntro);
    QCOMPARE(reopened.instrumentalFile, QStringLiteral("Test Singers - Click Song.instrumental.mp3"));
    QCOMPARE(readAll(QDir(saved.folder).filePath(reopened.instrumentalFile)), mp3Audio(musicBefore));
    QCOMPARE(reopened.introMadeFrom, musicSha256(music));
    QCOMPARE(reopened.introMadeMs, lyrics::kFksIntroMs);
    // The pair plays, and the music kept beside it is not a song.
    QVERIFY(resolveSongPair(saved.mp3Path).pair.isValid());
    const QList<LibrarySong> library =
        scanLibrary(dir.filePath(QStringLiteral("songs")), dir.filePath(QStringLiteral("library.sqlite")));
    QCOMPARE(library.size(), 1);
}

void TestSongMakerExport::theOpeningIsKeptMadeAgainOrTurnedOff()
{
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Click Song"),
                               QStringLiteral("Test Singers"), 6);
    KaraokeProject project = clickProject();
    // Made beforehand (as the Song Maker does, so saving does not wait).
    const QString made = work.filePath(QStringLiteral("opening.mp3"));
    QString error;
    QVERIFY2(makeIntroMp3(song.mp3Path, made, &error), qPrintable(error));
    QVERIFY(introMp3Needed(project, {}, song.mp3Path));
    SavedSong saved;
    // One made for other music is refused.
    QVERIFY(!saveNewSong(project, song.mp3Path, data.filePath(QStringLiteral("songs")), &saved, &error, {},
                         IntroMp3{made, QByteArray(32, 'x')}));
    QVERIFY2(saveNewSong(project, song.mp3Path, data.filePath(QStringLiteral("songs")), &saved, &error, {},
                         IntroMp3{made, musicSha256(song.mp3Path)}),
             qPrintable(error));
    QCOMPARE(mp3Audio(readAll(saved.mp3Path)), mp3Audio(readAll(made)));
    const QByteArray withOpening = readAll(saved.mp3Path);

    // Only the lyrics changed: the same MP3, not made again.
    KaraokeProject loaded;
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QVERIFY(!introMp3Needed(loaded, saved.projectPath, QDir(saved.folder).filePath(loaded.instrumentalFile)));
    loaded.lyrics.lines[0].startMs = 1100;
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error), qPrintable(error));
    QCOMPARE(readAll(saved.mp3Path), withOpening);

    // Turned off: the song plays from the music itself, times as before.
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    loaded.fksIntro = false;
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error), qPrintable(error));
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(loaded.instrumentalFile, QStringLiteral("Test Singers - Click Song.mp3"));
    QVERIFY(loaded.introMadeFrom.isEmpty());
    QVERIFY(!QFile::exists(QDir(saved.folder).filePath(QStringLiteral("Test Singers - Click Song.instrumental.mp3"))));
    QCOMPARE(mp3Audio(readAll(saved.mp3Path)), mp3Audio(readAll(song.mp3Path)));
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.introMs, qint64(0));
    QVERIFY(shown.intro.isEmpty());
    QCOMPARE(shown.lines[0].startMs, 1100 + kMp3LyricsOffsetMs);

    // On again: made again from the music.
    loaded.fksIntro = true;
    QVERIFY(introMp3Needed(loaded, saved.projectPath, saved.mp3Path));
    QVERIFY2(updateSavedSong(loaded, saved.projectPath, &error), qPrintable(error));
    QVERIFY(loadProject(saved.projectPath, &loaded, &error));
    QCOMPARE(readAll(QDir(saved.folder).filePath(loaded.instrumentalFile)), mp3Audio(readAll(song.mp3Path)));
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.lines[0].startMs, 1100 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
}

void TestSongMakerExport::aSongSavedBeforeTheOpeningGetsIt()
{
    // A song saved before the opening existed: its project has no word of
    // it and its MP3 is the music itself.
    QTemporaryDir work;
    QTemporaryDir data;
    const auto song = makeSong(work.filePath(QStringLiteral("one")), QStringLiteral("Click Song"),
                               QStringLiteral("Test Singers"), 6);
    KaraokeProject project = clickProject();
    project.fksIntro = false;
    SavedSong saved;
    QString error;
    QVERIFY2(saveNewSong(project, song.mp3Path, data.filePath(QStringLiteral("songs")), &saved, &error),
             qPrintable(error));
    QJsonObject json = QJsonDocument::fromJson(readAll(saved.projectPath)).object();
    json.remove(QStringLiteral("fksIntro"));
    json.remove(QStringLiteral("introMadeFrom"));
    QVERIFY(testmedia::writeFile(saved.projectPath, QJsonDocument(json).toJson()));
    const QByteArray oldMusic = mp3Audio(readAll(saved.mp3Path));

    KaraokeProject old;
    QVERIFY(loadProject(saved.projectPath, &old, &error));
    QVERIFY(old.fksIntro);  // on, unless turned off
    QCOMPARE(old.instrumentalFile, QStringLiteral("Test Singers - Click Song.mp3"));
    QVERIFY(introMp3Needed(old, saved.projectPath, saved.mp3Path));
    // Saved again (with nothing changed): the opening is added; the music and
    // every time in the project stay as they were.
    QVERIFY2(updateSavedSong(old, saved.projectPath, &error), qPrintable(error));
    KaraokeProject now;
    QVERIFY(loadProject(saved.projectPath, &now, &error));
    QCOMPARE(readAll(QDir(saved.folder).filePath(now.instrumentalFile)), oldMusic);
    QCOMPARE(now.lyrics.lines[0].startMs, old.lyrics.lines[0].startMs);
    QCOMPARE(now.lyrics.lines[1].endMs, old.lyrics.lines[1].endMs);
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.lines[0].startMs, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(readId3Tags(saved.mp3Path).title, QStringLiteral("Click Song"));
}

void TestSongMakerExport::aSongWithAShorterOpeningGetsTheNewLength()
{
    // A song saved with the first, 3 s opening (its project records the music
    // the opening was made from, but not the length: projects did not then).
    // Saved again, it gets today's opening, made again from the same music;
    // its lyrics move by exactly that, once; the project's times stay.
    QTemporaryDir dir;
    const QString wav = dir.filePath(QStringLiteral("clicks.wav"));
    QVERIFY(testmedia::writeFile(wav, clickWav(6, {44100, 5 * 44100})));
    const QString music = dir.filePath(QStringLiteral("music.mp3"));
    QString error;
    QVERIFY2(convertAudio(wav, music, AudioTarget::Mp3, &error), qPrintable(error));
    SavedSong saved;
    QVERIFY2(saveNewSong(clickProject(), music, dir.filePath(QStringLiteral("songs")), &saved, &error),
             qPrintable(error));
    // As it was saved then: the MP3 that plays has 3 s of opening.
    const QString old = dir.filePath(QStringLiteral("old-opening.mp3"));
    QVERIFY2(makeIntroMp3(music, old, &error, {}, lyrics::kFksIntroMsBeforeRecorded), qPrintable(error));
    QVERIFY(testmedia::writeFile(saved.mp3Path, readAll(old)));
    QJsonObject json = QJsonDocument::fromJson(readAll(saved.projectPath)).object();
    QVERIFY(json.contains(QStringLiteral("introMadeMs")));
    json.remove(QStringLiteral("introMadeMs"));
    QVERIFY(testmedia::writeFile(saved.projectPath, QJsonDocument(json).toJson()));
    const QList<qint16> before = decodedLeft(music);
    const qsizetype oldSamples = lyrics::fksIntroSamplesFor(lyrics::kFksIntroMsBeforeRecorded);
    QCOMPARE(bestLag(before, decodedLeft(saved.mp3Path), oldSamples - 40, oldSamples + 40), oldSamples);

    KaraokeProject project;
    QVERIFY(loadProject(saved.projectPath, &project, &error));
    QCOMPARE(project.introMadeMs, lyrics::kFksIntroMsBeforeRecorded);
    QCOMPARE(project.introMadeFrom, musicSha256(QDir(saved.folder).filePath(project.instrumentalFile)));
    QVERIFY(introMp3Needed(project, saved.projectPath, QDir(saved.folder).filePath(project.instrumentalFile)));
    // An opening made beforehand with another length is refused.
    QVERIFY(!updateSavedSong(project, saved.projectPath, &error, {},
                             IntroMp3{old, project.introMadeFrom, lyrics::kFksIntroMsBeforeRecorded}));
    // Renamed only: its 3 s opening is kept exactly (nothing made again).
    SavedSong renamed;
    QVERIFY2(renameSavedSong(saved.projectPath, QStringLiteral("Clicks Renamed"), QStringLiteral("Tester"), &renamed,
                             &error),
             qPrintable(error));
    QCOMPARE(mp3Audio(readAll(renamed.mp3Path)), mp3Audio(readAll(old)));
    {
        KaraokeProject r;
        QVERIFY(loadProject(renamed.projectPath, &r, &error));
        QCOMPARE(r.introMadeMs, lyrics::kFksIntroMsBeforeRecorded);
        QCOMPARE(r.introMadeFrom, project.introMadeFrom);
        QCOMPARE(r.countIns.size(), project.countIns.size());
        lyrics::ModernLyrics kept;
        QString whyNot;
        QVERIFY2(lyrics::loadFor(renamed.mp3Path, &kept, &whyNot), qPrintable(whyNot));
        QCOMPARE(kept.introMs, lyrics::kFksIntroMsBeforeRecorded);
        QCOMPARE(kept.lines[0].startMs, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMsBeforeRecorded);
    }
    // Given a key only: the same.
    QVERIFY2(editSavedSongDetails(renamed.projectPath,
                                  SongDetails{QStringLiteral("Clicks Renamed"), QStringLiteral("Tester"), 9}, &renamed,
                                  &error),
             qPrintable(error));
    QCOMPARE(mp3Audio(readAll(renamed.mp3Path)), mp3Audio(readAll(old)));
    {
        KaraokeProject r;
        QVERIFY(loadProject(renamed.projectPath, &r, &error));
        QCOMPARE(r.introMadeMs, lyrics::kFksIntroMsBeforeRecorded);
        QCOMPARE(r.originalKey, 9);
    }
    saved = renamed;
    QVERIFY(loadProject(saved.projectPath, &project, &error));
    QVERIFY2(updateSavedSong(project, saved.projectPath, &error), qPrintable(error));

    KaraokeProject now;
    QVERIFY(loadProject(saved.projectPath, &now, &error));
    QCOMPARE(now.introMadeMs, lyrics::kFksIntroMs);
    QCOMPARE(now.lyrics.lines[0].startMs, qint64(1000));
    QCOMPARE(now.lyrics.lines[1].endMs, qint64(5000));
    QCOMPARE(bestLag(before, decodedLeft(saved.mp3Path), lyrics::kFksIntroSamples - 40, lyrics::kFksIntroSamples + 40),
             qsizetype(lyrics::kFksIntroSamples));
    lyrics::ModernLyrics shown;
    QString why;
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.introMs, lyrics::kFksIntroMs);
    QCOMPARE(shown.lines[0].startMs, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(shown.lines[1].endMs, 5000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    // Saved once more, unchanged: the new opening is kept, nothing moves again.
    const QByteArray played = readAll(saved.mp3Path);
    QVERIFY(!introMp3Needed(now, saved.projectPath, QDir(saved.folder).filePath(now.instrumentalFile)));
    QVERIFY2(updateSavedSong(now, saved.projectPath, &error), qPrintable(error));
    QCOMPARE(mp3Audio(readAll(saved.mp3Path)), mp3Audio(played));
    QVERIFY2(lyrics::loadFor(saved.mp3Path, &shown, &why), qPrintable(why));
    QCOMPARE(shown.lines[0].startMs, 1000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
}

void TestSongMakerExport::keptMusicIsReplacedWhole()
{
    // Kept, then kept again for the same way: the new one, whole, and nothing
    // left beside it; its MPEG audio exactly (no tags, not encoded again).
    QTemporaryDir data;
    QTemporaryDir work;
    const auto a = makeSong(work.filePath(QStringLiteral("a")), QStringLiteral("One"), QStringLiteral("Test"), 5);
    const auto b = makeSong(work.filePath(QStringLiteral("b")), QStringLiteral("Two"), QStringLiteral("Test"), 6);
    const QByteArray recording(32, '\x42');
    SoundLevel level;
    level.measured = true;
    QString error;
    QVERIFY(keptMusic(data.path(), recording, QStringLiteral("ensemble")).isEmpty());
    QVERIFY2(keepMusic(data.path(), recording, QStringLiteral("ensemble"), a.mp3Path, level, &error), qPrintable(error));
    QCOMPARE(readAll(keptMusic(data.path(), recording, QStringLiteral("ensemble"))), mp3Audio(readAll(a.mp3Path)));
    QVERIFY2(keepMusic(data.path(), recording, QStringLiteral("ensemble"), b.mp3Path, level, &error), qPrintable(error));
    QCOMPARE(readAll(keptMusic(data.path(), recording, QStringLiteral("ensemble"))), mp3Audio(readAll(b.mp3Path)));
    QVERIFY2(keepMusic(data.path(), recording, QString(), a.mp3Path, level, &error), qPrintable(error));
    QCOMPARE(keptMethods(data.path(), recording), (QStringList{QString(), QStringLiteral("ensemble")}));
    const QDir folder(QDir(keptMusicRoot(data.path())).filePath(QString::fromLatin1(recording.toHex())));
    QCOMPARE(folder.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
             (QStringList{QStringLiteral("difference"), QStringLiteral("ensemble")}));
    // Not kept: no recording known, or a way that is not a plain name.
    QVERIFY(!keepMusic(data.path(), QByteArray(), QStringLiteral("ensemble"), a.mp3Path, level));
    QVERIFY(!keepMusic(data.path(), recording, QStringLiteral("../x"), a.mp3Path, level));
    QVERIFY(!keepMusic(data.path(), recording, QStringLiteral("stems"), work.filePath(QStringLiteral("none.mp3")), level));
    QVERIFY(keptMusic(data.path(), recording, QStringLiteral("stems")).isEmpty());
    forgetKeptMusic(data.path(), recording, QStringLiteral("ensemble"));
    forgetKeptMusic(data.path(), recording, QString());
    QVERIFY(!folder.exists());
}

void TestSongMakerExport::singingAtOnceIsOnScreenWhenTheMusicStarts()
{
    // The singing starts with the music: the first page is drawn unseen
    // while the opening is black and is all there when the music starts, before
    // the first word (and never lit before then).
    KaraokeProject project = clickProject();
    project.lyrics.lines = linesFromText(QStringLiteral(
        "every word of a long first line right away\nand a second line under it\nthird\nfourth line here"));
    for (int i = 0; i < project.lyrics.lines.size(); ++i) {
        project.lyrics.lines[i].startMs = i * 1200;
        project.lyrics.lines[i].endMs = i * 1200 + 1100;
    }
    QString error;
    QVERIFY(completeTimes(project.lyrics, &error));
    const QByteArray cdg = cdgFor(project, PlaybackIntro{lyrics::kFksIntroMs});
    cdg::CdgDecoder decoder;
    decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
    const auto lit = [&decoder](qint64 at) {
        decoder.reset();
        decoder.advanceTo(at);
        QImage frame(cdg::CdgDecoder::kWidth, cdg::CdgDecoder::kHeight, QImage::Format_ARGB32);
        decoder.renderArgb32(reinterpret_cast<std::uint32_t*>(frame.bits()), frame.bytesPerLine() / 4);
        int n = 0;
        for (int y = 0; y < frame.height(); ++y)
            for (int x = 0; x < frame.width(); ++x)
                n += qGray(frame.pixel(x, y)) > 100;
        return n;
    };
    QVERIFY(lit(1700) > 1000);  // the opening still shows
    qint64 dark = 1700;
    while (dark < lyrics::kFksIntroMs && lit(dark) > 0)
        dark += 20;
    qInfo("CD+G opening with the singing at once: dark from %lld ms", static_cast<long long>(dark));
    QVERIFY(dark >= lyrics::kFksIntroMs - 1300);
    QCOMPARE(lit(lyrics::kFksIntroMs - 5), 0);
    const int atStart = lit(lyrics::kFksIntroMs + kMp3LyricsOffsetMs - 1);
    QVERIFY(atStart > 1000);
    QCOMPARE(lit(lyrics::kFksIntroMs + 10), atStart);  // all at once
    // Nothing more of the page is drawn after that: what is lit later is
    // only the sweep of the sung words (same pixels, other colour).
    QCOMPARE(decoder.skippedInstructions(), std::size_t(0));
}

void TestSongMakerExport::theCdgOpeningFitsItsLength()
{
    // Only standard instructions, finished (faded to black) before the music,
    // with time to spare for the song's own screen.
    cdg::CdgEncoder encoder;
    drawFksIntro(encoder, lyrics::kFksIntroMs);
    const std::int64_t last = cdg::CdgEncoder::packetTimeMs(encoder.packetCount() - 1);
    qInfo("CD+G opening: %zu packets, the last at %lld ms", encoder.packetCount(), static_cast<long long>(last));
    QVERIFY(last < lyrics::kFksIntroMs);
    const CdgIntroPicture picture = cdgIntroPicture();
    int logo = 0;
    int name = 0;
    for (int y = 0; y < picture.indices.height(); ++y) {
        for (int x = 0; x < picture.indices.width(); ++x) {
            const int i = picture.indices.pixelIndex(x, y);
            logo += i >= 1 && i <= 6;
            name += i == 9 || i == 10;
            if (i != 0) {
                // Inside the safe area of every player.
                QVERIFY(x >= 6 && x < 294 && y >= 12 && y < 204);
            }
        }
    }
    QVERIFY(logo > 800);
    QVERIFY(name > 200);
    // The finished stream decodes cleanly from the start.
    const std::vector<std::uint8_t> stream = encoder.finish(lyrics::kFksIntroMs);
    cdg::CdgDecoder decoder;
    decoder.setData(stream);
    decoder.advanceTo(lyrics::kFksIntroMs);
    QCOMPARE(decoder.skippedInstructions(), std::size_t(0));
    // For looking at by eye: FKS_SNAPSHOT_DIR=<folder> (3x, as a player shows it).
    const QString folder = qEnvironmentVariable("FKS_SNAPSHOT_DIR");
    if (!folder.isEmpty()) {
        decoder.reset();
        for (const qint64 at : {800, 1300, 2000, 2700}) {
            decoder.advanceTo(at);
            QImage frame(cdg::CdgDecoder::kWidth, cdg::CdgDecoder::kHeight, QImage::Format_ARGB32);
            decoder.renderArgb32(reinterpret_cast<std::uint32_t*>(frame.bits()), frame.bytesPerLine() / 4);
            frame.scaled(frame.size() * 3).save(QDir(folder).filePath(QStringLiteral("cdg-opening-%1ms.png").arg(at)));
        }
    }
}

QTEST_MAIN(TestSongMakerExport)
#include "tst_songmakerexport.moc"
