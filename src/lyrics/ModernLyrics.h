#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>

// Modern timed lyrics: the ".fkslyrics" sidecar beside a song's MP3 + CD+G
// (format: docs/design/v0.2.0-modern-karaoke.md). Frankie's player shows
// these instead of the CD+G when they are present, valid, of a supported
// version and made for the very audio being played; otherwise the CD+G is
// shown exactly as before. All times are milliseconds of the audio as the
// player reports its position.
namespace lyrics {

struct Word {
    QString text;
    qint64 startMs = 0;
    qint64 endMs = 0;
};

struct Line {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString section;  // e.g. "Chorus" (shown as a label), may be empty
    QList<Word> words;
};

struct Section {
    QString kind;  // "instrumental", or a structure name ("verse", "chorus", ...)
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString label;
};

// Dots counting down to a vocal entrance: one disappears on each beat.
struct CountIn {
    QList<qint64> beatsMs;
    qint64 entranceMs = 0;
};

struct TimingAnchor {
    qint64 beat = 0;
    qint64 ms = 0;
};

struct Timing {
    QString meter;                // "4/4", "3/4", "6/8", ... (may be empty)
    QList<TimingAnchor> anchors;  // beat number -> time, increasing
    double confidence = 0;
    bool manual = false;
};

struct ModernLyrics {
    static constexpr int kVersion = 1;

    QString title;
    QString artist;
    // The key the original recording is in, as given when the song was made
    // ("F#m", "Bb": music::MusicalKey::name), or empty. Not the Key
    // (transpose) setting the song is played at.
    QString originalKey;
    QString audioFile;        // the MP3's file name when exported
    qint64 durationMs = 0;
    QByteArray audioSha256;   // of the MP3's MPEG audio (tags excluded)
    qint64 offsetMs = 0;      // already added to every time (MP3 encoder delay)
    // Silence at the start of the MP3 itself, before the music (the FKS
    // opening): already added to every time, like offsetMs.
    qint64 introMs = 0;
    Timing timing;
    QList<Section> sections;
    QList<Line> lines;
    QList<CountIn> countIns;
    QString style = QStringLiteral("dark-gold");
    // What is shown during the introMs of silence: "fks" (the Frankie's
    // Karaoke Studio opening card), or empty (the song's title page).
    QString intro;
};

// Limits (also documented in the format).
inline constexpr qint64 kMaxFileBytes = 4 * 1024 * 1024;
inline constexpr int kMaxLines = 3000;
inline constexpr int kMaxWordsPerLine = 64;
inline constexpr int kMaxWordLength = 200;
inline constexpr int kMaxCountIns = 500;
inline constexpr int kMaxCountInDots = 16;
inline constexpr int kMaxAnchors = 20000;
inline constexpr int kMaxSections = 1000;
inline constexpr qint64 kMaxDurationMs = 2LL * 60 * 60 * 1000;
inline constexpr qint64 kEndSlackMs = 5000;
inline constexpr qint64 kMaxIntroMs = 10000;

// Reads and checks a sidecar. False with *error (plain words) for anything
// that is not a complete, consistent, supported version-1 document.
bool parse(const QByteArray& json, ModernLyrics* out, QString* error);
QByteArray serialize(const ModernLyrics& lyrics);

// The MPEG audio of an MP3 file: without leading ID3v2 tags and a trailing
// ID3v1 tag (so changing tags does not change it).
QByteArray mpegAudioPayload(const QByteArray& mp3File);
// SHA-256 of that payload, read from disk; empty if unreadable.
QByteArray mp3AudioSha256(const QString& mp3Path);

// The sidecar for an MP3 (same folder and name, ".fkslyrics" in any letter
// case), or empty when there is none.
QString sidecarPathFor(const QString& mp3Path);

// Loads the sidecar for an MP3 when it is valid and made for that MP3's
// audio. False with *why (for the log) otherwise; no sidecar at all is
// false with an empty *why.
// Reads a sidecar file, at most kMaxFileBytes (false with *why if larger or
// unreadable).
bool readSidecar(const QString& path, QByteArray* bytes, QString* why);

bool loadFor(const QString& mp3Path, ModernLyrics* out, QString* why);

} // namespace lyrics
