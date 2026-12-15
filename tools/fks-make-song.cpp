// Karaoke Song Maker from the command line (the same steps as the program):
//
//   fks-make-song <music file> --title T --artist A --out <folder>
//                 [--lyrics <text file>] [--engine <engine folder>] [--work <folder>]
//
// Separates the voice, listens to the words, times the lyrics (the text
// file's lines when given, otherwise the words heard), and saves
// "<Artist - Title>.mp3/.cdg/.fksproj" into --out. The music file is only
// read. Progress and a timing report go to the terminal.
//
//   fks-make-song --beats <music file>
//
// Only finds the beat of a music file (as is done for a song's music without
// the voice) and prints it: tempo, time signature, how sure, the grid.
//
//   fks-make-song --project <copy.fksproj> --voice <voice audio> --out <new.fksproj>
//                 (--listen-again | --time-words hand|all | --refine keep-hand|all)
//
// For checking the timing on a song already made, on a COPY of its project
// (the copy is only read; the result is written to --out): --listen-again
// times the project's words from what was heard as making it would, then
// listens again to the parts it missed; --time-words times the words of the
// lines placed by hand (or of all timed lines) from their starts; --refine
// times the words to the singing as "Refine Timing Automatically" does and
// takes what it offers (keep-hand: as offered; all: the lines set by hand
// too). Prints what was timed (line numbers and times only).
#include "GstMp3Startup.h"
#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"
#include "maker/MusicMethods.h"
#include "maker/PartListener.h"
#include "maker/PlaybackLyrics.h"
#include "maker/ReviewFlags.h"
#include "maker/SoundLevel.h"
#include "maker/SongSaver.h"
#include "maker/VoiceTimer.h"
#include "maker/VoiceTiming.h"

#include <QCommandLineParser>
#include <QEventLoop>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMap>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>

#include <gst/gst.h>

using namespace maker;

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    gst_init(&argc, &argv);
    if (QString why; !gstmp3::serialiseDecoderStartup(&why) && gstmp3::guardRequired()) {
        QTextStream(stderr) << "error: the MP3 decoder start-up guard could not be installed: " << why << Qt::endl;
        return 1;
    }
    QTextStream out(stdout);
    QCommandLineParser parser;
    parser.addPositionalArgument(QStringLiteral("music"), QStringLiteral("the music file"));
    parser.addOption({QStringLiteral("title"), QStringLiteral("song title"), QStringLiteral("title")});
    parser.addOption({QStringLiteral("artist"), QStringLiteral("artist"), QStringLiteral("artist")});
    parser.addOption({QStringLiteral("out"), QStringLiteral("where to save"), QStringLiteral("folder")});
    parser.addOption({QStringLiteral("lyrics"),
                      QStringLiteral("the song's words, one line per line (kept exactly; only timed)"),
                      QStringLiteral("file")});
    parser.addOption({QStringLiteral("computer-writes"),
                      QStringLiteral("advanced: no --lyrics; the words are written from what is heard (a draft that "
                                     "can mishear or invent words)")});
    parser.addOption({QStringLiteral("engine"), QStringLiteral("engine folder"), QStringLiteral("folder")});
    parser.addOption({QStringLiteral("work"), QStringLiteral("working folder"), QStringLiteral("folder")});
    parser.addHelpOption();
    parser.addOption({QStringLiteral("beats"), QStringLiteral("only find the beat of the music file")});
    parser.addOption({QStringLiteral("music-way"),
                      QStringLiteral("how the music without the voice is made: ensemble (Combined; the default when the "
                                     "engine has the RoFormer weights), roformer (Older Recordings), difference (the "
                                     "default otherwise) or stems"),
                      QStringLiteral("way")});
    parser.addOption({QStringLiteral("project"), QStringLiteral("a copy of a song's project (only read)"),
                      QStringLiteral("file")});
    parser.addOption({QStringLiteral("voice"), QStringLiteral("the song's voice alone"), QStringLiteral("file")});
    parser.addOption({QStringLiteral("listen-again"), QStringLiteral("time as making would, listening again where missed")});
    parser.addOption({QStringLiteral("time-words"), QStringLiteral("time the words of lines placed by hand (hand) or of "
                                                                   "every timed line (all)"),
                      QStringLiteral("which")});
    parser.addOption({QStringLiteral("refine"), QStringLiteral("time the words to the singing, as Refine Timing "
                                                               "Automatically (keep-hand or all)"),
                      QStringLiteral("which")});
    parser.addOption({QStringLiteral("brand"),
                      QStringLiteral("save a made song (or an unfinished one's draft.fksproj; only read) again as a new "
                                     "song in --out, with the FKS opening (nothing separated or timed again)"),
                      QStringLiteral("project")});
    parser.addOption({QStringLiteral("no-opening"), QStringLiteral("with --brand: without the FKS opening")});
    parser.addOption({QStringLiteral("save-again"),
                      QStringLiteral("save a saved song again in its own folder, as the Song Maker's Save does (use a "
                                     "copy: the folder is replaced; a different opening is made again)"),
                      QStringLiteral("project")});
    parser.process(app);
    if (parser.isSet(QStringLiteral("save-again"))) {
        const QString path = parser.value(QStringLiteral("save-again"));
        QString error;
        KaraokeProject project;
        if (!loadProject(path, &project, &error)) {
            out << "cannot read the project: " << error << Qt::endl;
            return 1;
        }
        const qint64 before = project.fksIntro ? project.introMadeMs : 0;
        if (!updateSavedSong(project, path, &error)) {
            out << "not saved: " << error << Qt::endl;
            return 1;
        }
        KaraokeProject now;
        loadProject(path, &now, &error);
        out << "saved again: " << path << " (opening " << before << " ms before, " << (now.fksIntro ? now.introMadeMs : 0)
            << " ms now)" << Qt::endl;
        return 0;
    }
    if (parser.isSet(QStringLiteral("brand"))) {
        const QString path = parser.value(QStringLiteral("brand"));
        QString error;
        KaraokeProject project;
        if (!loadProject(path, &project, &error) || !parser.isSet(QStringLiteral("out"))) {
            out << "needs a readable project (" << error << ") and --out" << Qt::endl;
            return 1;
        }
        // The music as made (a saved song's, or an unfinished song's work)
        // and its voice; times are the music's own: the opening moves them.
        const QDir folder = QFileInfo(path).dir();
        const QString music = folder.filePath(project.instrumentalFile.isEmpty() ? QStringLiteral("instrumental.mp3")
                                                                                 : project.instrumentalFile);
        QString voice = folder.filePath(project.voiceFile.isEmpty() ? QStringLiteral("voice.mp3") : project.voiceFile);
        if (!QFileInfo::exists(voice))
            voice.clear();
        project.fksIntro = !parser.isSet(QStringLiteral("no-opening"));
        project.introMadeFrom.clear();
        project.introMadeMs = 0;
        SavedSong saved;
        if (!saveNewSong(project, music, parser.value(QStringLiteral("out")), &saved, &error, voice)) {
            out << "not saved: " << error << Qt::endl;
            return 1;
        }
        out << "saved: " << saved.mp3Path
            << (project.fksIntro ? QStringLiteral(" (with the FKS opening, %1 ms)").arg(lyrics::kFksIntroMs) : QString())
            << Qt::endl;
        return 0;
    }
    if (parser.isSet(QStringLiteral("project"))) {
        QString error;
        KaraokeProject project;
        if (!loadProject(parser.value(QStringLiteral("project")), &project, &error)) {
            out << "cannot read the project: " << error << Qt::endl;
            return 1;
        }
        const QString dataFolder =
            QDir::homePath() + QStringLiteral("/Library/Application Support/Granda/FrankiesKaraokeStudio");
        QString why;
        const auto setup = EngineSetup::load(parser.value(QStringLiteral("engine")).isEmpty()
                                                 ? EngineSetup::defaultFolder(dataFolder)
                                                 : parser.value(QStringLiteral("engine")),
                                             &why);
        const QString voice = parser.value(QStringLiteral("voice"));
        if (!setup || voice.isEmpty() || !parser.isSet(QStringLiteral("out"))) {
            out << "needs the engine (" << why << "), --voice and --out" << Qt::endl;
            return 1;
        }
        // The voice MP3 the Song Maker keeps plays that much late; a WAV does not.
        const qint64 late = voice.endsWith(QLatin1String(".mp3"), Qt::CaseInsensitive) ? kMp3LyricsOffsetMs : 0;
        QTemporaryDir scratch;
        QList<QList<HeardWord>> byPart;
        const auto listen = [&](const QList<TimeSpan>& parts) {
            PartListener listener(*setup, voice, parts, scratch.filePath(QStringLiteral("parts")), late);
            QEventLoop loop;
            QObject::connect(&listener, &PartListener::finished, &loop, &QEventLoop::quit);
            QElapsedTimer clock;
            clock.start();
            listener.start();
            if (listener.isRunning())
                loop.exec();
            out << "listened to " << listener.partsListenedTo() << " of " << parts.size() << " part(s) in "
                << clock.elapsed() / 1000.0 << " s; heard " << listener.heard().size() << " word(s)"
                << (listener.error().isEmpty() ? QString() : QStringLiteral(" (") + listener.error() + QLatin1Char(')'))
                << Qt::endl;
            byPart = listener.heardByPart();
            return listener.heard();
        };
        const auto summary = [&](const QList<LyricLine>& lines) {
            int timed = 0;
            for (const LyricLine& l : lines)
                timed += l.startMs >= 0 ? 1 : 0;
            out << timed << " of " << lines.size() << " line(s) timed" << Qt::endl;
        };
        if (parser.isSet(QStringLiteral("refine"))) {
            VoiceTimer timer(*setup, voice, project.lyrics.lines, project.lyrics.durationMs,
                             scratch.filePath(QStringLiteral("timing")), late);
            QEventLoop loop;
            QObject::connect(&timer, &VoiceTimer::finished, &loop, &QEventLoop::quit);
            QElapsedTimer clock;
            clock.start();
            timer.start();
            if (timer.isRunning())
                loop.exec();
            if (!timer.error().isEmpty()) {
                out << "could not time the words to the singing: " << timer.error() << Qt::endl;
                return 1;
            }
            out << "timed to the singing in " << clock.elapsed() / 1000.0 << " s" << Qt::endl;
            QList<RefinedLine> proposal = refinedTiming(project.lyrics, project.heard, timer.timing());
            const bool all = parser.value(QStringLiteral("refine")) == QLatin1String("all");
            const char* kinds[] = {"better", "same", "hand-set", "not sure"};
            for (RefinedLine& r : proposal) {
                if (all && r.kind == RefinedLine::Kind::HandSet)
                    r.chosen = true;
                out << "  line " << r.line + 1 << ": " << kinds[int(r.kind)] << (r.chosen ? " (taken)" : "")
                    << ", now " << r.before.startMs / 1000.0 << " -> " << r.after.startMs / 1000.0
                    << (r.moveMs < 0 ? QStringLiteral(" (had no time)") : QStringLiteral(", moves up to %1 ms").arg(r.moveMs))
                    << Qt::endl;
            }
            const QStringList words = wordsOf(project.lyrics.lines);
            int gaveWay = 0;
            const int changed = applyRefinedTiming(project.lyrics.lines, proposal, &gaveWay);
            if (wordsOf(project.lyrics.lines) != words) {
                out << "the words changed: refused" << Qt::endl;
                return 4;
            }
            out << changed << " line(s) changed; " << gaveWay << " gave way to lines kept as they were" << Qt::endl;
        } else if (parser.isSet(QStringLiteral("listen-again"))) {
            QStringList text;
            for (const LyricLine& l : std::as_const(project.lyrics.lines))
                text << l.text();
            const QList<LyricLine> supplied = linesFromText(text.join(QLatin1Char('\n')));
            QList<LyricLine> first = supplied;
            alignLyrics(first, project.heard);
            tidyTimes(first, project.lyrics.durationMs);
            out << "first listening: ";
            summary(first);
            const QList<TimeSpan> parts =
                partsToListenAgain(first, project.voiceHeard, project.heard, project.lyrics.durationMs);
            for (const TimeSpan& p : parts)
                out << "  again: " << p.first / 1000.0 << " - " << p.second / 1000.0 << " s" << Qt::endl;
            const QList<HeardWord> heard = mergeHeard(project.heard, listen(parts), parts);
            QList<LyricLine> second = supplied;
            alignLyrics(second, heard);
            tidyTimes(second, project.lyrics.durationMs);
            out << "listening again: ";
            summary(second);
            if (wordsOf(second) != wordsOf(supplied)) {
                out << "the words changed: refused" << Qt::endl;
                return 4;
            }
            // Written back: lines set by hand exactly as they were (only the
            // others take the times found), and every part name kept.
            const auto at = [](qint64 ms) { return ms >= 0 ? QString::number(ms / 1000.0) : QStringLiteral("-"); };
            QList<LyricLine> written = project.lyrics.lines;
            for (int l = 0; l < second.size(); ++l) {
                const LyricLine& original = project.lyrics.lines[l];
                out << "  line " << l + 1 << ": project " << at(original.startMs)
                    << (original.manual ? " (by hand, kept)" : "") << ", first " << at(first[l].startMs)
                    << ", again " << at(second[l].startMs) << Qt::endl;
                if (!original.manual) {
                    written[l] = second[l];
                    written[l].section = original.section;
                }
            }
            if (wordsOf(written) != wordsOf(project.lyrics.lines)) {
                out << "the words changed: refused" << Qt::endl;
                return 4;
            }
            project.lyrics.lines = written;
            project.heard = heard;
        } else {
            const QString which = parser.value(QStringLiteral("time-words"));
            QList<int> lines;
            for (int l = 0; l < project.lyrics.lines.size(); ++l) {
                const LyricLine& line = project.lyrics.lines[l];
                if (which == QLatin1String("all") ? line.startMs >= 0 : wordsNeedTiming(line))
                    lines << l;
            }
            out << lines.size() << " line(s) to time the words of" << Qt::endl;
            const WordTimingPlan plan = wordTimingParts(project.lyrics, lines);
            listen(plan.parts);
            const QList<LyricLine> before = project.lyrics.lines;
            const WordTimingReport report = timeWordsFromStarts(project.lyrics, plan, byPart);
            out << "timed " << report.timed.size() << ", not heard " << report.notHeard.size() << ", words to check "
                << report.wordsToCheck << " of " << report.words << ", starts that seem early " << report.startsOff
                << Qt::endl;
            if (wordsOf(project.lyrics.lines) != wordsOf(before)) {
                out << "the words changed: refused" << Qt::endl;
                return 4;
            }
            for (const int l : lines) {
                const LyricLine& line = project.lyrics.lines[l];
                QStringList times;
                for (const TimedWord& w : line.words)
                    times << QStringLiteral("%1%2").arg(w.startMs / 1000.0, 0, 'f', 2).arg(w.confidence < kNotSureConfidence ? "?" : "");
                out << "  line " << l + 1 << " (start " << before[l].startMs / 1000.0 << (line.startMs == before[l].startMs ? ", kept" : ", MOVED")
                    << "): " << times.join(QLatin1Char(' ')) << Qt::endl;
            }
        }
        if (!saveProject(project, parser.value(QStringLiteral("out")), &error)) {
            out << "cannot save: " << error << Qt::endl;
            return 1;
        }
        return 0;
    }
    if (parser.isSet(QStringLiteral("beats")) && parser.positionalArguments().size() == 1) {
        QTemporaryDir temp;
        const QString wav = temp.filePath(QStringLiteral("music.wav"));
        QString error;
        if (!convertAudio(parser.positionalArguments().first(), wav, AudioTarget::Wav44kStereo, &error)) {
            out << "cannot read: " << error << Qt::endl;
            return 1;
        }
        AudioSamples audio;
        if (!readWavMono(wav, 11025, &audio, &error)) {
            out << "cannot read: " << error << Qt::endl;
            return 1;
        }
        QElapsedTimer clock;
        clock.start();
        const BeatAnalysis a = analyseBeats(audio);
        const TimingMap map = timingFromBeats(a);
        out << "seconds " << audio.mono.size() / double(audio.rate) << " analysed in " << clock.elapsed() << " ms\n"
            << "bpm " << a.bpm << " meter " << a.meter.text() << " (sure " << a.meterConfidence << ")"
            << " confidence " << a.confidence << " beats " << a.beatsMs.size() << "\n"
            << "grid: " << (map.anchors.size() == 2 ? "steady" : "follows the tempo") << ", " << map.anchors.size()
            << " anchors, average bpm " << map.averageBpm() << ", first beat " << (map.hasGrid() ? map.msAt(0) : -1)
            << " ms, first downbeat " << (map.hasGrid() ? map.msAt(map.downbeat) : -1) << " ms\n";
        if (map.hasGrid()) {
            double lo = 1e9, hi = 0;
            for (qint64 t = map.anchors.first().ms; t < map.anchors.last().ms; t += 5000) {
                lo = std::min(lo, map.bpmAt(t));
                hi = std::max(hi, map.bpmAt(t));
            }
            out << "local tempo " << lo << " .. " << hi << "\n";
        }
        return 0;
    }
    if (parser.positionalArguments().size() != 1 || !parser.isSet(QStringLiteral("title"))
        || !parser.isSet(QStringLiteral("out")))
        parser.showHelp(2);
    const QString music = QFileInfo(parser.positionalArguments().first()).absoluteFilePath();

    if (!parser.isSet(QStringLiteral("beats")) && parser.isSet(QStringLiteral("lyrics"))
        == parser.isSet(QStringLiteral("computer-writes"))) {
        QTextStream(stderr) << "Give the words with --lyrics <file> (or, advanced, --computer-writes)." << Qt::endl;
        return 1;
    }
    const QString dataFolder = QDir::homePath() + QStringLiteral("/Library/Application Support/Granda/FrankiesKaraokeStudio");
    QString why;
    const auto setup = EngineSetup::load(parser.value(QStringLiteral("engine")).isEmpty()
                                             ? EngineSetup::defaultFolder(dataFolder)
                                             : parser.value(QStringLiteral("engine")),
                                         &why);
    if (!setup) {
        out << "Engine: " << why << Qt::endl;
        return 1;
    }
    QTemporaryDir scratch;
    // Absolute: the engine's processes do not run in this folder.
    const QString work = parser.value(QStringLiteral("work")).isEmpty()
                             ? scratch.filePath(QStringLiteral("job"))
                             : QFileInfo(parser.value(QStringLiteral("work"))).absoluteFilePath();
    // The words given, read first: where the first listening missed them,
    // the job listens again (as in the program).
    QList<LyricLine> supplied;
    if (parser.isSet(QStringLiteral("lyrics"))) {
        QFile text(parser.value(QStringLiteral("lyrics")));
        if (!text.open(QIODevice::ReadOnly)) {
            out << "Cannot read the lyrics file" << Qt::endl;
            return 1;
        }
        supplied = linesFromText(QString::fromUtf8(text.readAll()));
    }
    MakeJob job(*setup, music, work);
    if (!supplied.isEmpty())
        job.setWordsToTime(supplied);
    // As the Song Maker window: the cleanest way when the engine can.
    const QString way = parser.isSet(QStringLiteral("music-way"))
        ? parser.value(QStringLiteral("music-way"))
        : setup->roformerModel.isEmpty() ? QStringLiteral("difference") : QStringLiteral("ensemble");
    if (!isMusicMethod(way)) {
        out << "--music-way is ensemble, roformer, difference or stems" << Qt::endl;
        return 1;
    }
    if (!setup->canMake(way)) {
        out << "This engine cannot make the music that way: set it up again." << Qt::endl;
        return 1;
    }
    job.setInstrumentalMethod(way);
    out << "Music without the voice: " << way << Qt::endl;
    QElapsedTimer clock;
    clock.start();
    QString lastStage;
    QObject::connect(&job, &MakeJob::changed, &job, [&] {
        if (job.stageText() != lastStage) {
            out << QStringLiteral("[%1 s] %2").arg(clock.elapsed() / 1000.0, 0, 'f', 1).arg(job.stageText()) << Qt::endl;
            lastStage = job.stageText();
        }
    });
    QObject::connect(&job, &MakeJob::finished, &app, &QCoreApplication::quit);
    job.start();
    if (job.stage() != MakeJob::Stage::Done && job.stage() != MakeJob::Stage::Failed)
        app.exec();
    if (job.stage() != MakeJob::Stage::Done) {
        out << "Failed: " << job.message() << Qt::endl;
        return 1;
    }

    QFile heardFile(job.heardJson());
    if (!heardFile.open(QIODevice::ReadOnly)) {
        out << "Failed: no transcription" << Qt::endl;
        return 1;
    }
    QList<HeardWord> heard = heardWordsFromWhisperJson(heardFile.readAll(), &why);
    if (parser.isSet(QStringLiteral("lyrics")) && why.isEmpty()) {
        int again = 0;
        QString againError;
        heard = withHeardAgain(heard, job.heardAgainJson(), &again, &againError);
        if (!againError.isEmpty())
            out << "Listening again: " << againError << Qt::endl;
        if (again > 0)
            out << "Listened again to " << again << " part(s) where words were missed" << Qt::endl;
    }
    KaraokeProject project;
    project.lyrics.title = parser.value(QStringLiteral("title"));
    project.lyrics.artist = parser.value(QStringLiteral("artist"));
    project.lyrics.durationMs = job.durationMs();
    project.sourcePath = music;
    project.sourceSize = QFileInfo(music).size();
    project.sourceSha256 = fileSha256(music);
    project.separationModel = setup->separationModel + QStringLiteral(" (vocals); instrumental = original - vocals");
    project.heard = heard.mid(0, kMaxProjectHeardWords);
    if (parser.isSet(QStringLiteral("lyrics"))) {
        project.lyrics.lines = supplied;
        AlignmentReport report = alignLyrics(project.lyrics.lines, heard);
        tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
        VoiceTimingReport voice;
        QString voiceError;
        const bool toVoice =
            timeFromVoiceFile(project.lyrics.lines, job.voiceTimingJson(), project.lyrics.durationMs, &voice, &voiceError);
        if (toVoice)
            out << QStringLiteral("Timed to the singing: %1 line(s), %2 not sure; %3 of %4 word(s) also heard there; %5 to check")
                       .arg(voice.timed.size()).arg(voice.notSure.size()).arg(voice.agreed).arg(voice.words).arg(voice.wordsToCheck)
                << Qt::endl;
        else
            out << "Not timed to the singing" << (voiceError.isEmpty() ? QString() : QStringLiteral(": ") + voiceError)
                << Qt::endl;
        if (wordsOf(project.lyrics.lines) != wordsOf(supplied)) {
            out << "Not saved: timing changed the words given (this must not happen)." << Qt::endl;
            return 4;
        }
        report.uncertainLines.clear();
        for (int i = 0; i < project.lyrics.lines.size(); ++i) {
            if (project.lyrics.lines[i].startMs < 0)
                report.uncertainLines.append(i);
        }
        project.transcriptionModel = QStringLiteral("typed by the user; timed with ") + QFileInfo(setup->whisperModel).fileName()
                                     + (toVoice ? QStringLiteral(" and to the singing") : QString());
        out << QStringLiteral("Timing: %1 of %2 typed words heard (%3 %), %4 line(s) to check by hand")
                   .arg(report.matched).arg(report.words).arg(report.coverage() * 100, 0, 'f', 0)
                   .arg(report.uncertainLines.size())
            << Qt::endl;
        for (const int line : report.uncertainLines)
            project.uncertainLines << project.lyrics.lines[line].text();
        if (!report.uncertainLines.isEmpty()) {
            out << "Not saved: some lines need their time set by hand (in the program)." << Qt::endl;
            return 3;
        }
    } else {
        project.lyrics.lines = draftLinesFromHeard(heard);
        int toCheck = 0;
        QFile check(job.heardCheckJson());
        if (check.open(QIODevice::ReadOnly))
            toCheck = markWordsHeardDifferently(project.lyrics.lines, heardWordsFromWhisperJson(check.readAll()));
        tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
        project.transcriptionModel = QFileInfo(setup->whisperModel).fileName() + QStringLiteral(" (draft, not checked)");
        out << QStringLiteral("Draft lyrics: %1 lines from %2 heard words; %3 words heard differently a second time")
                   .arg(project.lyrics.lines.size())
                   .arg(heard.size())
                   .arg(toCheck)
            << Qt::endl;
    }
    // The beat and where the voice is, as the program does (optional).
    if (!readAnalysisFile(job.analysisJson(), &project.timing, &project.voiceHeard))
        out << "The beat was not found: no count-ins (it can be tapped in the program)." << Qt::endl;
    else
        out << QStringLiteral("Beat: %1 a minute, %2 (confidence %3)")
                   .arg(project.timing.averageBpm(), 0, 'f', 1)
                   .arg(project.timing.meter.text())
                   .arg(project.timing.confidence, 0, 'f', 2)
            << Qt::endl;
    updateAutomaticTiming(project);
    SavedSong saved;
    project.level = readLevelFile(job.levelJson());
    if (way != QLatin1String("difference")) {
        project.instrumentalMethod = projectMusicMethod(way);
        project.separationModel = separationModelFor(way, setup->separationModel);
    }
    if (project.level.measured)
        out << QStringLiteral("Music: peak %1 dBFS, average %2 dBFS, clipped in %3 place(s) (%4 ms)")
                   .arg(project.level.peakDb, 0, 'f', 1)
                   .arg(project.level.loudnessDb, 0, 'f', 1)
                   .arg(project.level.clips)
                   .arg(project.level.clippedMs)
            << Qt::endl;
    // What the editor would ask to be checked (kinds and counts only: no words).
    {
        QMap<int, int> kinds;
        const QList<ReviewFlag> flags = reviewFlags(project);
        for (const ReviewFlag& f : flags)
            ++kinds[int(f.kind)];
        QStringList parts;
        static const char* names[] = {"no time", "not sure", "repeated", "odd timing", "no voice", "missing words",
                                      "long line", "short line", "beat", "count-in", "sound"};
        for (auto it = kinds.begin(); it != kinds.end(); ++it)
            parts << QStringLiteral("%1 %2").arg(it.value()).arg(QLatin1String(names[it.key()]));
        out << QStringLiteral("To check: %1 (%2)").arg(flags.size()).arg(parts.join(QStringLiteral(", ")))
            << Qt::endl;
    }
    if (!saveNewSong(project, job.instrumentalMp3(), parser.value(QStringLiteral("out")), &saved, &why,
                     job.voiceMp3())) {
        out << "Not saved: " << why << Qt::endl;
        return 1;
    }
    out << QStringLiteral("Saved in %1 s:\n  %2\n  %3\n  %4")
               .arg(clock.elapsed() / 1000.0, 0, 'f', 1)
               .arg(saved.mp3Path, saved.cdgPath, saved.projectPath)
        << Qt::endl;
    return 0;
}
