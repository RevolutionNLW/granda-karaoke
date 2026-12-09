#pragma once

// One MP3 decoder starts at a time.
//
// Why: every mpg123 decoder start (mpg123_new) re-runs libmpg123's CPU check.
// On ARM (Apple Silicon) that check calls sigsetjmp() on a single static
// jmp_buf shared by the whole process. macOS's setjmp briefly keeps the
// caller's return address in that buffer while it makes two system calls,
// so two threads starting MP3 decoders at the same moment can overwrite each
// other's return address, and the program jumps to address 0x1 and crashes
// (SIGBUS). The app often starts two together: the player with a Song Maker
// preview, background key detection or the Smart Autoplay End analysis, or a
// Song Maker conversion. x86 (Windows) checks the CPU without shared state;
// the guard is installed there too, so every platform runs the same code.
//
// How: serialiseDecoderStartup() registers a subclass of GStreamer's own
// mpg123audiodec, using only public GObject/GStreamer API (g_type_register_static
// and gst_element_register), one rank above mpg123audiodec. decodebin, uridecodebin
// and playbin pick decoders by rank, so every MP3 they decode uses the subclass.
// The subclass changes one thing: its GstAudioDecoder start() (the only
// place gst-mpg123 calls mpg123_new) runs under a process-wide mutex. Decoding,
// seeking, flushing and stopping are mpg123audiodec's own code, unlocked and
// unchanged, so the decoded samples, and the lyrics timing that follows the
// audio position, are exactly as before.

#include <QString>

namespace gstmp3 {

// The registered decoder's element (factory) name.
inline constexpr char kSerialisedDecoder[] = "fksmpg123audiodec";

// Call right after gst_init, before any pipeline exists. Safe to call more
// than once; only the first call does anything. Returns false, with the
// reason in *detail, when the guard could not be installed; no decoder element
// is then registered, so MP3s would still be decoded by plain mpg123audiodec
// (see guardRequired() for when the program must stop instead).
bool serialiseDecoderStartup(QString* detail = nullptr);

// True where libmpg123's CPU check races (ARM, e.g. Apple Silicon): there a
// program that cannot install the guard must not decode MP3s. On x86 (the
// Windows laptop) the check is cpuid, with no shared state, and the guard is
// a precaution only.
bool guardRequired();

// For tests: how many decoder starts passed through the guard, and the most
// that were ever inside it at once (1 when the guard works).
struct StartupStats {
    quint64 starts = 0;
    int mostAtOnce = 0;
};
StartupStats startupStats();

} // namespace gstmp3
