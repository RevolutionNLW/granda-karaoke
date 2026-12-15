#include "SongMakerCheck.h"

#include "KaraokePlayer.h"
#include "SongPair.h"
#include "cdg/CdgDecoder.h"
#include "library/Id3Reader.h"
#include "maker/AudioConvert.h"
#include "maker/KaraokeExport.h"
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"
#include "maker/SongSaver.h"
#include "maker/VoiceTiming.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <functional>

#include <gst/gst.h>

namespace songmakercheck {

namespace {

class Report {
public:
    void check(bool ok, const QString& what, const QString& detail = {})
    {
        line(QStringLiteral("[%1] %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), what,
                                              detail.isEmpty() ? QString() : QStringLiteral(": ") + detail));
        if (!ok)
            ++m_failures;
    }
    void note(const QString& what, const QString& detail) { line(QStringLiteral("[INFO] %1: %2").arg(what, detail)); }
    void line(const QString& text)
    {
        std::fputs((text + QLatin1Char('\n')).toUtf8().constData(), stdout);
        std::fflush(stdout);
    }
    int failures() const { return m_failures; }

private:
    int m_failures = 0;
};

bool waitFor(const std::function<bool()>& done, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && !timer.hasExpired(timeoutMs)) {
        QEventLoop loop;
        QTimer::singleShot(50, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return done();
}

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

int run(const QString& dataFolder, const QString& musicFile, const QString& exportFolder, const QString& lyricsFile)
{
    Report report;
    report.line(QStringLiteral("Frankie's Karaoke Studio - Song Maker check"));
    report.note(QStringLiteral("Version"), QCoreApplication::applicationVersion());
    report.note(QStringLiteral("Program folder"), QCoreApplication::applicationDirPath());
    report.note(QStringLiteral("Data folder"), dataFolder);
    if (musicFile.isEmpty() || exportFolder.isEmpty()) {
        report.line(QStringLiteral("Usage: --song-maker-check <music file> <export folder>"));
        return 2;
    }
    const QByteArray sourceBefore = maker::fileSha256(musicFile);
    report.check(!sourceBefore.isEmpty(), QStringLiteral("Music file can be read"), QFileInfo(musicFile).fileName());

    QString error;
    const bool started = KaraokePlayer::initializeGStreamer(&error);
    report.check(started, QStringLiteral("Audio system starts"), error);
    if (!started)
        return 1;
    // Where each audio part comes from: a packaged copy uses only its own.
    const bool packaged = QFileInfo(QCoreApplication::applicationDirPath()
                                    + QStringLiteral("/lib/gstreamer-1.0")).isDir();
    const QString programFolder = QDir::cleanPath(QCoreApplication::applicationDirPath());
    QStringList outside;
    for (const maker::AudioComponent& c : maker::requiredAudioComponents()) {
        if (GstElementFactory* factory = gst_element_factory_find(c.element)) {
            if (GstPlugin* plugin = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory))) {
                const QString file = QDir::cleanPath(QString::fromUtf8(gst_plugin_get_filename(plugin)));
                if (packaged && !file.startsWith(programFolder + QLatin1Char('/')))
                    outside << QLatin1String(c.element);
                gst_object_unref(plugin);
            }
            gst_object_unref(factory);
        }
    }
    const QStringList missing = maker::missingAudioComponents();
    report.check(missing.isEmpty(), QStringLiteral("Song Maker audio parts present"), missing.join(QStringLiteral(", ")));
    report.check(outside.isEmpty(), QStringLiteral("Song Maker audio parts come from this copy"),
                 outside.isEmpty() ? (packaged ? QStringLiteral("packaged") : QStringLiteral("development build"))
                                   : outside.join(QStringLiteral(", ")));
    if (!missing.isEmpty())
        return 1;

    const auto setup = maker::EngineSetup::load(maker::EngineSetup::defaultFolder(dataFolder), &error);
    report.check(setup.has_value(), QStringLiteral("Song Maker engine installed"), error);
    if (!setup)
        return 1;

    // Make: the same job the window runs.
    // A fresh, private working folder (removed at the end): nothing that
    // already exists is ever cleared.
    QDir().mkpath(QDir(dataFolder).filePath(QStringLiteral("maker")));
    QTemporaryDir scratch(QDir(dataFolder).filePath(QStringLiteral("maker/check-XXXXXX")));
    report.check(scratch.isValid(), QStringLiteral("Working folder"), scratch.path());
    if (!scratch.isValid())
        return 1;
    const QString work = scratch.filePath(QStringLiteral("job"));
    maker::MakeJob job(*setup, musicFile, work);
    // The words given, read once: where they are missed, the job listens
    // again; they are then timed and must come back exactly.
    const QList<maker::LyricLine> supplied =
        lyricsFile.isEmpty() ? QList<maker::LyricLine>{} : maker::linesFromText(QString::fromUtf8(readAll(lyricsFile)));
    if (!lyricsFile.isEmpty()) {
        report.check(!supplied.isEmpty(), QStringLiteral("Words given"), QFileInfo(lyricsFile).fileName());
        if (supplied.isEmpty())
            return 1;
        job.setWordsToTime(supplied);
    }
    QElapsedTimer clock;
    clock.start();
    QString stage;
    QObject::connect(&job, &maker::MakeJob::changed, &job, [&] {
        if (job.stageText() != stage) {
            stage = job.stageText();
            report.note(QStringLiteral("Stage"), QStringLiteral("%1 s %2").arg(clock.elapsed() / 1000.0, 0, 'f', 1).arg(stage));
        }
    });
    job.start();
    waitFor([&job] {
        return job.stage() == maker::MakeJob::Stage::Done || job.stage() == maker::MakeJob::Stage::Failed
               || job.stage() == maker::MakeJob::Stage::Cancelled;
    }, 30 * 60 * 1000);
    report.check(job.stage() == maker::MakeJob::Stage::Done, QStringLiteral("Song made (voice separated, words heard)"),
                 job.stage() == maker::MakeJob::Stage::Done
                     ? QStringLiteral("%1 s for %2 s of music").arg(clock.elapsed() / 1000).arg(job.durationMs() / 1000)
                     : job.message());
    if (job.stage() != maker::MakeJob::Stage::Done)
        return 1;

    QList<maker::HeardWord> heard = maker::heardWordsFromWhisperJson(readAll(job.heardJson()), &error);
    if (!lyricsFile.isEmpty() && error.isEmpty()) {
        int again = 0;
        QString againError;
        heard = maker::heardWithListeningAgain(job, heard, &again, &againError);
        report.check(againError.isEmpty(), QStringLiteral("Listened again where words were missed"),
                     againError.isEmpty() ? QStringLiteral("%1 part(s)").arg(again) : againError);
        if (!againError.isEmpty())
            return 1;
    }
    report.check(!heard.isEmpty(), QStringLiteral("Words heard with their times"),
                 heard.isEmpty() ? error : QStringLiteral("%1 words").arg(heard.size()));
    if (heard.isEmpty())
        return 1;
    maker::KaraokeProject project;
    project.lyrics.title = QFileInfo(musicFile).completeBaseName().section(QStringLiteral(" - "), -1).trimmed();
    project.lyrics.artist = QFileInfo(musicFile).completeBaseName().section(QStringLiteral(" - "), 0, 0).trimmed();
    project.lyrics.durationMs = job.durationMs();
    if (lyricsFile.isEmpty()) {
        report.note(QStringLiteral("Words"), QStringLiteral("written by listening"));
        project.lyrics.lines = maker::draftLinesFromHeard(heard);
        if (QFileInfo::exists(job.heardCheckJson()))
            report.note(QStringLiteral("Words to check"),
                        QStringLiteral("%1 heard differently a second time")
                            .arg(maker::markWordsHeardDifferently(
                                project.lyrics.lines, maker::heardWordsFromWhisperJson(readAll(job.heardCheckJson())))));
        maker::tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
    } else {
        report.note(QStringLiteral("Words"), QStringLiteral("typed (from %1), timed by listening").arg(QFileInfo(lyricsFile).fileName()));
        project.lyrics.lines = supplied;
        const maker::AlignmentReport aligned = maker::alignLyrics(project.lyrics.lines, heard);
        maker::tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
        if (!setup->alignScript.isEmpty()) {
            // An engine that can time the words to the singing must have.
            maker::VoiceTimingReport voice;
            QString voiceError;
            const bool toVoice = job.timedToVoice() == maker::MakeJob::VoiceTimed::Done
                                 && maker::timeFromVoiceFile(project.lyrics.lines, job.voiceTimingJson(),
                                                             project.lyrics.durationMs, &voice, &voiceError);
            report.check(toVoice, QStringLiteral("Typed words timed to the singing"),
                         toVoice ? QStringLiteral("%1 line(s); %2 not sure; %3 of %4 word(s) also heard there")
                                       .arg(voice.timed.size()).arg(voice.notSure.size()).arg(voice.agreed).arg(voice.words)
                                 : (voiceError.isEmpty() ? QStringLiteral("the word timer did not finish") : voiceError));
            if (!toVoice)
                return 1;
        }
        const bool kept = maker::wordsOf(project.lyrics.lines) == maker::wordsOf(supplied);
        report.check(kept, QStringLiteral("The words given are kept exactly (only timed)"));
        if (!kept)
            return 1;  // nothing is saved
        int untimed = 0;
        for (const maker::LyricLine& line : project.lyrics.lines)
            untimed += line.startMs < 0;
        const bool timed = !project.lyrics.lines.isEmpty() && untimed == 0;
        report.check(timed,
                     QStringLiteral("Typed words timed by listening"),
                     QStringLiteral("%1 of %2 words heard, %3 line(s) left to time by hand")
                         .arg(aligned.matched).arg(aligned.words).arg(untimed));
        if (!timed)
            return 1;  // no words, or the window would ask for times; nothing is saved
    }
    project.sourcePath = musicFile;
    project.sourceSize = QFileInfo(musicFile).size();
    project.sourceSha256 = sourceBefore;
    project.separationModel = setup->separationModel + QStringLiteral(" (vocals); instrumental = original - vocals");
    project.transcriptionModel = QStringLiteral("written by the computer (draft)");
    report.note(QStringLiteral("Lyric lines"), QString::number(project.lyrics.lines.size()));

    // Save, and read it back as the window would after a restart.
    maker::SavedSong saved;
    const QString songs = QDir(dataFolder).filePath(QStringLiteral("My Karaoke Songs"));
    project.level = maker::readLevelFile(job.levelJson());
    const bool savedOk = maker::saveNewSong(project, job.instrumentalMp3(), songs, &saved, &error, job.voiceMp3());
    report.check(savedOk, QStringLiteral("Song saved with its project"), savedOk ? saved.folder : error);
    if (!savedOk)
        return 1;
    maker::KaraokeProject loaded;
    const bool reloaded = maker::loadProject(saved.projectPath, &loaded, &error)
                          && maker::savedSongProjects(songs).contains(saved.projectPath)
                          && loaded.lyrics.lines.size() == project.lyrics.lines.size();
    report.check(reloaded, QStringLiteral("Saved song reads back (listed, same lines)"), error);
    if (!reloaded)
        return 1;

    // Export, and check the pair as Frankie's laptop will meet it.
    QDir().mkpath(exportFolder);
    const QString savedModern = QFileInfo(saved.mp3Path).dir().filePath(
        QFileInfo(saved.mp3Path).completeBaseName() + QStringLiteral(".fkslyrics"));
    const maker::ExportOutcome out =
        maker::exportSongs({maker::ExportSong{saved.mp3Path, saved.cdgPath, loaded.lyrics.title,
                                              loaded.lyrics.artist, savedModern,
                                              QString::fromLatin1(loaded.sourceSha256.toHex()), loaded.formerNames,
                                              maker::songIdentity(loaded), maker::originalKeyName(loaded)}},
                           exportFolder)
            .value(0);
    report.check(out.status != maker::ExportOutcome::Status::Failed, QStringLiteral("Exported for Frankie's laptop"),
                 out.status == maker::ExportOutcome::Status::Failed ? out.detail : out.mp3Path);
    if (out.status == maker::ExportOutcome::Status::Failed)
        return 1;
    const SongPairResult pair = resolveSongPair(out.mp3Path);
    lyrics::ModernLyrics modern;
    QString modernWhy;
    report.check(lyrics::loadFor(out.mp3Path, &modern, &modernWhy) && modern.lines.size() == loaded.lyrics.lines.size(),
                 QStringLiteral("Exported modern lyrics (.fkslyrics) match the MP3"),
                 modernWhy.isEmpty() ? QStringLiteral("%1 lines").arg(modern.lines.size()) : modernWhy);
    report.check(pair.pair.isValid(), QStringLiteral("Exported MP3 and CD+G pair up"), pair.error);
    const Id3Tags tags = readId3Tags(out.mp3Path);
    report.check(tags.title == loaded.lyrics.title && tags.artist == loaded.lyrics.artist,
                 QStringLiteral("Exported MP3 has the title and artist"), tags.artist + QStringLiteral(" / ") + tags.title);
    cdg::CdgDecoder decoder;
    const QByteArray cdg = readAll(out.cdgPath);
    decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
    decoder.advanceTo(decoder.durationMs());
    report.check(decoder.skippedInstructions() == 0 && decoder.trailingBytes() == 0
                     && decoder.durationMs() + 1000 >= loaded.lyrics.durationMs,
                 QStringLiteral("Exported CD+G decodes cleanly and lasts the whole song"),
                 QStringLiteral("%1 s").arg(decoder.durationMs() / 1000));

    // Play the exported pair, as Frankie's player does.
    if (pair.pair.isValid()) {
        KaraokePlayer player(nullptr, QStringLiteral("fakesink"));
        QString failure;
        QObject::connect(&player, &KaraokePlayer::errorOccurred, [&failure](const QString& m) { failure = m; });
        const bool loadedPair = player.load(pair.pair);
        player.setKeySemitones(2);
        player.setTempoPercent(90);
        player.play();
        const bool plays = loadedPair && waitFor([&player] { return player.positionMs() >= 3000; }, 15000);
        report.check(player.modernLyrics() != nullptr, QStringLiteral("The player shows the modern lyrics"));
        report.check(plays && failure.isEmpty() && player.decoder().packetsApplied() > 0,
                     QStringLiteral("Exported song plays with Key +2 and Tempo 90% and its lyrics follow"),
                     failure.isEmpty() ? QStringLiteral("position %1 ms").arg(player.positionMs()) : failure);
        player.stop();
    }

    report.check(maker::fileSha256(musicFile) == sourceBefore, QStringLiteral("Music file unchanged (SHA-256)"));
    report.line(report.failures() == 0 ? QStringLiteral("RESULT: PASS")
                                       : QStringLiteral("RESULT: FAIL (%1 problems)").arg(report.failures()));
    return report.failures() == 0 ? 0 : 1;
}

} // namespace songmakercheck
