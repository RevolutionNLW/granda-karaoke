#pragma once

#include "maker/SongLyrics.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QThread>

#include <atomic>
#include <memory>
#include <optional>

// The Karaoke Song Maker's engine (Mac-first; see
// docs/design/v0.2.0-karaoke-maker.md): the parts that need AI models run as
// separate processes, so the program itself never loads them and stays a
// plain karaoke player wherever the engine is not installed (Frankie's
// laptop). The engine is described by "engine.json" in its folder, written
// by packaging/maker/setup-maker-engine.sh.
namespace maker {

struct HeardWord;

class PartListener;
class VoiceTimer;

struct EngineSetup {
    QString folder;
    QString python;           // runs separateScript
    QString separateScript;   // packaging/maker/engine/fks_separate.py
    // packaging/maker/engine/fks_align.py: times the typed words to the
    // singing (VoiceTimer). Empty in engines set up before it existed: the
    // words are then timed from what is heard alone.
    QString alignScript;
    QString separationModel = QStringLiteral("htdemucs_ft");
    QString torchHome;        // where the separation weights are kept
    QString whisperCli;       // whisper.cpp command line
    QString whisperModel;     // ggml model file
    QString whisperDtw = QStringLiteral("large.v3");  // DTW preset of that model
    // Silero VAD for whisper.cpp: part of every engine, not used any more
    // (the whole voice is listened to: MakeJob::listen).
    QString vadModel;
    // Mel-Band RoFormer vocal weights (fks_roformer.py): the cleaner
    // ("ensemble") music. Empty in engines set up before it existed.
    QString roformerModel;
    // The ways its fks_separate.py makes the music (engine.json "musicWays").
    // Engines set up before it was written make difference, stems and (with
    // roformerModel) ensemble.
    QStringList musicWays;
    QString language = QStringLiteral("en");

    // Whether this engine can make the music this way (an engine name, or a
    // project's: "" is difference).
    bool canMake(const QString& method) const;

    // <application data>/maker-engine
    static QString defaultFolder(const QString& dataFolder);
    // Reads <folder>/engine.json and checks every file it names exists.
    static std::optional<EngineSetup> load(const QString& folder, QString* why);
};

// Makes the raw material of a karaoke song from a music file: the
// instrumental MP3 and what was heard in the vocal (with times). Everything
// is written inside workFolder; the music file is only read.
class MakeJob : public QObject {
    Q_OBJECT

public:
    enum class Stage {
        Waiting,
        Reading,
        Separating,
        Listening,
        ListeningAgain,
        TimingToVoice,
        Encoding,
        Analysing,
        Done,
        Failed,
        Cancelled
    };
    Q_ENUM(Stage)

    MakeJob(EngineSetup setup, QString source, QString workFolder, QObject* parent = nullptr);
    ~MakeJob() override;

    // How the music without the voice is made: "difference" (the original
    // minus the voice; the default), "stems" (the model's own), "ensemble"
    // (the original minus the average of Demucs's and RoFormer's voices) or
    // "roformer" (the original minus RoFormer's voice alone); see
    // MusicMethods.h. The last two need an engine that can (canMake); the
    // voice kept is Demucs's every way. musicOnly:
    // only the music is made (nothing is listened to; for making the music
    // of a song again). Before start().
    void setInstrumentalMethod(const QString& method, bool musicOnly = false);
    QString instrumentalMethod() const { return m_method; }
    // The user's words, only to find where listening missed them: after the
    // first listening, the parts of the voice where lines could not be
    // timed (or where it sings and nothing was heard) are listened to again
    // on their own (heardAgainJson). The words are never taken from what is
    // heard. Before start().
    void setWordsToTime(const QList<LyricLine>& lines) { m_wordsToTime = lines; }

    void start();
    // Stops whatever is running (the current process is asked to end, then
    // ended); the job finishes as Cancelled. Nothing outside workFolder exists.
    void cancel();

    Stage stage() const { return m_stage; }
    double progress() const { return m_progress; }  // 0..1 over the whole job
    QString stageText() const;                       // "Separating the voice", ...
    QString message() const { return m_message; }    // plain words when Failed
    // Rough seconds left (-1 while unknown), from the song length and the
    // speed measured so far.
    int secondsLeft() const;

    QString instrumentalMp3() const;
    QString vocalsWav() const;
    QString voiceMp3() const;   // the voice alone, for listening (not when musicOnly)
    QString levelJson() const;  // the music's level (SoundLevel), if it could be measured
    QString heardJson() const;
    // When the computer writes the words (no words to time): what a second
    // listening with other settings heard, to point out the words it heard
    // differently (markWordsHeardDifferently). Missing if it failed.
    QString heardCheckJson() const;
    // What listening again heard, and where (see readHeardAgain); missing
    // when nothing needed listening to again.
    QString heardAgainJson() const;
    // How listening again went (the packaged check fails on Failed; the
    // window and the tool go on with what was first heard).
    enum class Again { NotNeeded, Done, Failed };
    Again listenedAgain() const { return m_again; }
    // The words timed to the singing (VoiceTimer's result: read it with
    // readVoiceTiming, lateMs 0); missing when they could not be.
    QString voiceTimingJson() const;
    // How timing the words to the singing went (NotAvailable: an engine set
    // up before it existed, or nothing typed; the song is then timed from
    // what was heard alone).
    enum class VoiceTimed { NotAvailable, Done, Failed };
    VoiceTimed timedToVoice() const { return m_voiceTimed; }
    // The beat and where the voice is (BeatTracker); may be missing if they
    // could not be found (the song is made without them).
    QString analysisJson() const;
    qint64 durationMs() const { return m_durationMs; }

    // How much of the whole job each stage is (for progress); also used to
    // estimate time.
    static double stageWeight(Stage stage);

signals:
    void changed();
    void finished();

private:
    void setStage(Stage stage);
    void setStageProgress(double fraction);
    void fail(const QString& why);
    // partFrom/partSpan: the part of the stage this conversion is (a stage
    // of two conversions carries on from the first instead of starting again).
    void runConversion(Stage stage, const QString& input, const QString& output, int target,
                       void (MakeJob::*next)(), double partFrom = 0, double partSpan = 1);
    void read();
    void separate();
    void prepareListening();
    void listen();
    void listenToCheck();
    double expectedSeconds(Stage stage) const;  // how long a stage is expected to take
    void startListening(const QString& output, const QStringList& settings);
    void listenAgain();
    void timeToVoice();
    void encode();
    void encodeVoice();
    void analyse();
    void finish();
    void startProcess(const QString& program, const QStringList& arguments);
    void onProcessOutput();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

    EngineSetup m_setup;
    QString m_source;
    QString m_work;
    QString m_method = QStringLiteral("difference");
    bool m_musicOnly = false;
    Stage m_stage = Stage::Waiting;
    double m_progress = 0;
    double m_stageFraction = 0;
    double m_partFrom = 0;
    double m_partSpan = 1;
    QString m_message;
    qint64 m_durationMs = 0;
    QPointer<QProcess> m_process;
    QPointer<QThread> m_thread;  // a conversion in progress (joined on destruction)
    QList<LyricLine> m_wordsToTime;
    bool m_listeningToCheck = false;  // the second listening (heardCheckJson)
    PartListener* m_listener = nullptr;  // listening again (owned)
    Again m_again = Again::NotNeeded;
    VoiceTimer* m_voiceTimer = nullptr;  // timing the words to the singing (owned)
    VoiceTimed m_voiceTimed = VoiceTimed::NotAvailable;
    QByteArray m_stdout;
    QByteArray m_stderrTail;
    QString m_processError;
    bool m_processDone = false;
    std::shared_ptr<std::atomic_bool> m_cancelled;
    QElapsedTimer m_clock;
    QElapsedTimer m_stageClock;
};

// What was heard, with what the job heard again where words were missed
// merged in. *error says why that cannot be trusted: the heard-again file
// is damaged, or listening again was needed and failed (then what was
// first heard is returned). *parts: how many parts were heard again.
QList<HeardWord> heardWithListeningAgain(const MakeJob& job, const QList<HeardWord>& first, int* parts,
                                         QString* error);

} // namespace maker
