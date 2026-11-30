#include "ui/NowPlayingLine.h"

#include <algorithm>

namespace ui {

NowPlayingFit fitNowPlaying(const NowPlayingWidths& w)
{
    NowPlayingFit fit;
    const int room = std::max(0, w.room);
    const int withNext = room - w.nextCaption;
    const int songNeeds = std::min(w.song, room * 70 / 100);
    const int nextNeeds = std::min(w.next, w.nextShortest);
    fit.showNext = w.next > 0 && withNext - songNeeds >= nextNeeds;
    if (!fit.showNext) {
        // The status keeps some room (up to 30%) and takes no more than the
        // song's whole name leaves.
        fit.statusMax = std::max(std::min(w.status, room * 30 / 100), room - w.song);
        return fit;
    }
    fit.songMax = std::min(w.song, withNext - nextNeeds);
    // Next Up at least its least; then the status keeps a little (15%).
    fit.nextMax = std::max(nextNeeds, std::min(w.next, withNext - fit.songMax
                                                          - std::min(w.status, withNext * 15 / 100)));
    fit.statusMax = std::max(0, withNext - fit.songMax - fit.nextMax);
    return fit;
}

} // namespace ui
