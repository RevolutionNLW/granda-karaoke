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
#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"
#include "maker/ReviewFlags.h"
#include "maker/SoundLevel.h"
#include "maker/SongSaver.h"

#include <QCommandLineParser>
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
                      QStringLiteral("how the music without the voice is made: difference (default) or stems"),
                      QStringLiteral("way")});
    parser.process(app);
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
    MakeJob job(*setup, music, work);
    const QString way = parser.value(QStringLiteral("music-way"));
    if (!way.isEmpty() && way != QLatin1String("difference") && way != QLatin1String("stems")) {
        out << "--music-way is difference or stems" << Qt::endl;
        return 1;
    }
    job.setInstrumentalMethod(way.isEmpty() ? QStringLiteral("difference") : way);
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
    const QList<HeardWord> heard = heardWordsFromWhisperJson(heardFile.readAll(), &why);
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
        QFile text(parser.value(QStringLiteral("lyrics")));
        if (!text.open(QIODevice::ReadOnly)) {
            out << "Cannot read the lyrics file" << Qt::endl;
            return 1;
        }
        const QList<LyricLine> supplied = linesFromText(QString::fromUtf8(text.readAll()));
        project.lyrics.lines = supplied;
        AlignmentReport report = alignLyrics(project.lyrics.lines, heard);
        tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
        if (wordsOf(project.lyrics.lines) != wordsOf(supplied)) {
            out << "Not saved: timing changed the words given (this must not happen)." << Qt::endl;
            return 4;
        }
        report.uncertainLines.clear();
        for (int i = 0; i < project.lyrics.lines.size(); ++i) {
            if (project.lyrics.lines[i].startMs < 0)
                report.uncertainLines.append(i);
        }
        project.transcriptionModel = QStringLiteral("typed by the user; timed with ") + QFileInfo(setup->whisperModel).fileName();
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
        tidyTimes(project.lyrics.lines, project.lyrics.durationMs);
        project.transcriptionModel = QFileInfo(setup->whisperModel).fileName() + QStringLiteral(" (draft, not checked)");
        out << QStringLiteral("Draft lyrics: %1 lines from %2 heard words").arg(project.lyrics.lines.size()).arg(heard.size())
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
    if (way == QLatin1String("stems")) {
        project.instrumentalMethod = way;
        project.separationModel = setup->separationModel + QStringLiteral("; instrumental = the model's own");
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
