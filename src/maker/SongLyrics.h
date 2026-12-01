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
};

struct LyricLine {
    QList<TimedWord> words;
    qint64 startMs = -1;  // when singing of this line begins
    qint64 endMs = -1;    // when it ends

    QString text() const;
};

struct SongLyrics {
    QString title;
    QString artist;
    qint64 durationMs = 0;
    QList<LyricLine> lines;
};

// Splits plain text (one lyric line per text line; blank lines ignored) into
// untimed lines of words.
QList<LyricLine> linesFromText(const QString& text);

// Every line has a start and end inside the song, lines do not overlap and
// come in order, and every word has a time inside its line (words without
// their own times are given them: shared out over the line by length).
// False with *error (plain words) if the lines cannot be made consistent.
bool completeTimes(SongLyrics& lyrics, QString* error);

} // namespace maker
