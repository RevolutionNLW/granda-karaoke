#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

// Audio conversions for the Karaoke Song Maker, through the program's own
// GStreamer (any format it can play: FLAC, MP3, WAV, M4A, OGG, ...). The
// input is only read. The output is written to "<output>.partial" and
// renamed when complete, so it is never half-written. Blocking: call from a
// background thread; GStreamer must be initialised.
namespace maker {

enum class AudioTarget {
    Wav44kStereo,  // 16-bit PCM, 44.1 kHz, stereo: input to separation
    Wav16kMono,    // 16-bit PCM, 16 kHz, mono: input to transcription
    Mp3,           // LAME VBR (about 190 kbit/s), 44.1 kHz stereo, Xing header, no tags
    Mp3Best,       // the same at LAME's best VBR quality (about 245 kbit/s): for an MP3
                   // made again from a decoded MP3 (the FKS opening), so it loses as
                   // little as possible
};

struct ConvertControl {
    std::function<bool()> stop;                 // true: give up (returns false, *error empty)
    std::function<void(double)> progress;       // 0..1, from the streaming position
};

bool convertAudio(const QString& input, const QString& output, AudioTarget target, QString* error,
                  const ConvertControl& control = {});

// Length of a playable audio file in milliseconds (decoded), or -1.
qint64 audioDurationMs(const QString& path, QString* error = nullptr);

// Every GStreamer element the Song Maker's conversions need, with what it is
// for: reading each offered music format, and writing WAV and MP3. A
// packaged copy must carry all of them (packaging/macos/package-macos.sh;
// tests/tst_songmakerexport.cpp checks the list against it).
struct AudioComponent {
    const char* element;
    const char* purpose;
};
QList<AudioComponent> requiredAudioComponents();

// Plugins needed that provide no element of their own (format detection).
QStringList requiredAudioPlugins();

// The required components GStreamer cannot find, as "element (purpose)".
// GStreamer must be initialised.
QStringList missingAudioComponents();

// File-chooser patterns for the music formats the components above read.
QString offeredMusicFormats();

} // namespace maker
