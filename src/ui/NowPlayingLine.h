#pragma once

// How the Now Playing line shares its room between the song being sung,
// Next Up and the status. Now Playing comes first: Next Up is shown only
// where the song keeps its whole name (or, for a very long one, 70% of the
// room) and Next Up still has room for about 18 letters (or its whole name).
// Otherwise Next Up is left out; the line never grows for it.
namespace ui {

struct NowPlayingWidths {
    int room = 0;           // what the song, Next Up and the status share
    int nextCaption = 0;    // "NEXT UP:" and the gaps around it
    int song = 0;           // each text's whole width
    int next = 0;           // 0: there is no Next Up
    int status = 0;
    int nextShortest = 0;   // the least Next Up is worth showing in (18 letters)
};

struct NowPlayingFit {
    bool showNext = false;
    int songMax = -1;       // maximum widths; -1 for no limit
    int nextMax = -1;
    int statusMax = -1;
};

NowPlayingFit fitNowPlaying(const NowPlayingWidths& widths);

} // namespace ui
