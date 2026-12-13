#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>

// Timed lyrics of a song made by the Karaoke Song Maker: the master copy from
// which its CD+G lyrics are written (see docs/design/v0.2.0-karaoke-maker.md).
// Times are milliseconds from the start of the song; -1 means "not known".
namespace maker {

struct TimedWord {
    QString text;
    qint64 startMs = -1;
    qint64 endMs = -1;
    // How sure the computer is of the word and its time, 0..1: from how
    // clearly it was heard; 0 for a word that was not heard (its time is
    // shared out from its neighbours); -1 when not found by listening.
    double confidence = -1;
};

struct LyricLine {
    QList<TimedWord> words;
    qint64 startMs = -1;  // when singing of this line begins
    qint64 endMs = -1;    // when it ends
    bool manual = false;  // words or times set by hand (or checked): kept when timed automatically again
    // The part of the song that begins with this line, from a typed label
    // such as "[Chorus]" (shown in the editor; never sung). Empty: none.
    QString section;
    // Its words were timed by listening from the start it was given (Again >
    // Time the Words of ...): those times are the computer's, to check, until
    // the line is changed or checked by hand.
    bool wordsTimedByListening = false;
    // Its words were spread out by the program when it was placed (not heard,
    // not set one by one): waiting to be timed to the singing.
    bool wordsSpread = false;

    QString text() const;
};

struct SongLyrics {
    QString title;
    QString artist;
    qint64 durationMs = 0;
    QList<LyricLine> lines;
};

// Splits plain text (one lyric line per text line; blank lines ignored) into
// untimed lines of words. A line that is only a label in brackets
// ("[Verse 2]", "(Chorus)") is not sung: it names the part of the song that
// the next line begins (LyricLine::section).
QList<LyricLine> linesFromText(const QString& text);
// The words as plain text, the way linesFromText reads them: one line of
// the song per text line, a part's name ("[Chorus]") on its own line before
// the line that begins it, after a blank line. Nothing of the times. It
// reads back as the same words and parts for every line the editor can
// make (it refuses words that read as a part's name, and names a part in at
// most 40 letters without brackets); a line in a hand-edited file whose
// words read as a part's name would read back as one.
QString textOf(const QList<LyricLine>& lines);
// Every word, in order, exactly as written (each line's words, then a line
// break as "\n"): what must not change when the words are only timed.
QStringList wordsOf(const QList<LyricLine>& lines);
// The label of such a line ("Verse 2"), or empty if the line is sung.
QString sectionLabel(const QString& text);

// Makes automatically found times consistent: timed lines keep their order
// and never overlap, each lasts at least minLineMs, none runs past the song's
// end (a line pushed past it loses its time, for the user to set), and word
// times stay inside their line. Untimed lines are left as they are.
void tidyTimes(QList<LyricLine>& lines, qint64 durationMs, qint64 minLineMs = 200);

// Every line has a start and end inside the song, lines do not overlap and
// come in order, and every word has a time inside its line (words without
// their own times are given them: shared out over the line by length).
// False with *error (plain words) if the lines cannot be made consistent.
bool completeTimes(SongLyrics& lyrics, QString* error);

} // namespace maker
