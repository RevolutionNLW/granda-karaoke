# Song Maker: hearing the words more reliably

Status: candidate on `feature/song-maker-transcription` (from the v0.2.0 Song
Maker). Mac only, as the rest of the Song Maker. No new model, no engine
change: the installed whisper.cpp, model and separated voice are used as they
are.

## The problem

On a hard song (a 1980s pop recording with a light, doubled lead voice) the
words the computer wrote were poor: the title phrase was misheard the same
wrong way every time, passages were missed, repeats were made up, and
unrelated lines ran together. The voice separation and the word timing were
not the problem (both measured well before).

## How it was measured

Outside the repository (no recordings or lyrics in it):

- **Reference:** five finished songs whose owner typed every word (1,275
  words in all). Word error rate (WER) = (changed + missing + added words) /
  reference words, after lower-casing and dropping punctuation.
- **Input:** each song's saved separated voice (the same file the program
  listens to), whisper.cpp large-v3 q5_0 with DTW, as the program runs it.
- **Timing check:** the start of each matched word against the owner's saved
  times.
- **Hard song:** no human-checked words yet; how often the title phrase was
  heard right, runaway repeats, made-up phrases.
- Two more finished songs without typed words: repeats and made-up phrases
  only.

## What was found

| whisper.cpp settings | WER (5 songs) | changed / missing / added |
|---|---|---|
| as before: voice detection (Silero VAD), led by the words before | 23.0 % | 68 / 130 / 95 |
| not led by the words before (`-mc 0`) | 18.4 % | 61 / 161 / 13 |
| no voice detection, led by the words before | 63.2 % | runaway repeats |
| **no voice detection, `-mc 0`** | **8.5 %** | 74 / 14 / 20 |
| … and suppressing non-speech tokens | 8.2 % | within noise |
| … and a wider search (beam 8) | 9.1 % | |

- **Most missed words came from voice detection.** It drops quiet, breathy or
  doubled singing before whisper hears it (130 of 293 errors were missing
  words). On the two songs without typed words, listening to the whole voice
  heard 25–40 % more words, with no runaway repeats and no made-up phrases.
- **Mishearings that repeat, and made-up repeats, came from whisper being led
  by its own earlier words** (its default). Once a phrase is misheard it is
  "expected" again; with voice detection off as well, that runs away.
- Without both, every one of the five songs improved (from 8–34 % to
  5–12 %), the results were the same on every run, and the word times were as
  good as before (median error per song 40–280 ms either way). Time to
  listen: about 10–15 s a song on the M5, as before.
- On the hard song, the title phrase went from heard right 0 of 7 times to
  3 of 5; the middle of the song (where 41 s had been heard as one piece of
  18 words) now has 33 words in shorter pieces, and the end 20 words instead
  of 9. One short repeated run remains.

Tried and **not** used:

- **The other separated voice** (Mel-Band RoFormer, already installed for the
  cleanest music): 9.0 % (as good, not better) on the five songs, but the
  hard song's title phrase was heard right 7 of 7 times. The program does not
  keep that voice (only the engine's separation script could), so using it
  would mean setting the engine up again: left as a possible next step.
- **Choosing between two listenings word by word** (the surer one): 8.2 %, a
  little better on the five songs, worse on the hard one. Not worth it.
- **Giving whisper the typed or found words as a prompt:** harmful. With
  approximate lyrics (8 % of the words swapped for others, a line left out, a
  line added) as the prompt carried into every window, whisper wrote 104 of
  the swapped-in words that were never sung, and the WER went to 68 %. The
  typed words are only ever compared with what was heard.
- **Listening again to short difficult passages on their own:** worse (8.5 %
  to 9.5 %): whisper does better with the song around them. So there is no
  "listen to this passage again" in the editor; Again > Time the Words of the
  Chosen Lines already re-times chosen lines.

## What changed

1. **Listening** (`MakeJob::listen`, `PartListener`): the whole separated voice,
   without voice detection, `-mc 0`. The engine still carries the voice
   detection model (no engine change); it is not used.
2. **Words the computer writes: a second listening to check them.** When
   there are no typed words, whisper listens a second time with a wider search
   (`-bs 8 -bo 8`, `heard-check.json`). A word it hears differently, or not at
   all, where it heard that line, is marked not sure
   (`markWordsHeardDifferently`), so the check list asks about it. The words
   are never taken from the second listening. Measured: 3.9 % of the words are
   pointed out, 62 % of them really wrong (a third of all wrong words), against
   33 % for the words whisper itself was unsure of. On the hard song both
   remaining mishearings of the title phrase are pointed out. It adds one more
   listening (about 10–15 s); it failing is not the song failing.
3. **Typed words that sounded different** (review flags): for typed words,
   such as words found online, each line's words are lined up with the words
   heard while it is sung (`lineUpWords`); a typed word heard clearly
   (`kSoundedDifferentConfidence` = 0.85) as another word is shown as
   *"typed" sounded like "heard"*, on that line, with the first such word
   selected. The typed words are never changed; "It is right" marks the line
   as checked, and it is not asked about again. Before, a single unheard word
   on a line was not shown at all.

   Measured with approximate lyrics made from the owner's words (8 % of
   words swapped for words not sung, one sung line left out, one unsung line
   added): the check list now names 84 of 94 swapped words (26 of 94 before);
   the added lines (5 of 5) and left-out lines (4 of 5, as singing without
   words) were already found. On the owner's correct words, about one line in
   eight shows "sounded like" (whisper mishearing correct words); a lower bar
   found a few more swapped words but showed more correct lines.

**Word timing is not disturbed.** The five songs were made again end to end
from their recordings with their typed words (`fks-make-song --lyrics`,
before and after). Where both saved, the final word times matched the
owner's saved times as before (median 0 / 0 / 90 ms before, 0 / 0 / 80 ms
after). More of the typed words were also heard (by song: 236→260,
138→159, 161→166, 257→281, 261→290), the computer listened again to fewer
parts, and one song that could not be saved before (lines left to place by
hand) now could; another still needs one line placed by hand, as before.

The workflow for approximate words is the existing one: type or paste them,
make the song, go through the check list (now with "sounded like"), correct
or confirm each line in the editor, and the corrected words are what is timed
(Again > Time the Words ... or Refine Timing).

## Limits

- The hard song has no human-checked words yet, so its numbers are only the
  title phrase and repeats. WER on it needs the owner to check a reference.
- whisper still mishears some words confidently; the second listening and
  "sounded like" point out many of them, not all.
- "Sounded like" compares with what was heard while the line is sung (from
  half a second before it starts): a line timed far from its singing is
  compared with the wrong words. Lines with no time are not compared.
