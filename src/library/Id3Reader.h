#pragma once

#include <QByteArray>
#include <QString>

struct Id3Tags {
    QString title;
    QString artist;
    QString album;
    QString albumArtist;
    QString track;
    QString version;
    // The key frame (TKEY, "initial key"), as written; and whether the file
    // says it was made by the program's Song Maker (TXXX "FKS Song"): only
    // then is its key trusted as the song's original key (see songKeyFromTags).
    QString initialKey;
    bool madeBySongMaker = false;
    bool hasV1 = false;
    bool hasV2 = false;

    bool isEmpty() const;
};

Id3Tags readId3Tags(const QString& mp3Path);
// The original key a file's tags give (0-23, music::MusicalKey::index), or -1:
// only from a song made by the Song Maker, whose key the user chose (key
// frames written by other programs are often guesses, in other notations).
int songKeyFromTags(const Id3Tags& tags);
Id3Tags parseId3v2(const QByteArray& head);
Id3Tags parseId3v1(const QByteArray& tail128);
bool isPlaceholderTagValue(const QString& value);
