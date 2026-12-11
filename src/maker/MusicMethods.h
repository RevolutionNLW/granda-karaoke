#pragma once

#include <QList>
#include <QString>

namespace maker {

// The ways the music without the voice can be made, by their engine names
// (fks_separate.py --instrumental). A project writes "" for "difference".
//
//   ensemble    "Combined (Two AI Models)": the original minus the average of
//               Demucs's and Mel-Band RoFormer's voices (the default when the
//               engine has the RoFormer weights)
//   roformer    "Older Recordings (RoFormer)": the original minus RoFormer's
//               voice alone (the 11 Dec 2026 comparison's "Version 2")
//   difference  "The First Way (Demucs)": the original minus Demucs's voice
//   stems       "The Model's Own Instruments (Demucs)": Demucs's other parts
//
// The names say what tends to suit; they decide nothing: whichever sounds
// best is chosen by ear. Every way keeps Demucs's voice for timing the words.
struct MusicMethod {
    QString engineName;
    QString label;
    bool more = false;  // under "More Methods"
};

// In the order they are offered.
const QList<MusicMethod>& musicMethods();
bool isMusicMethod(const QString& engineName);
// "difference" (and anything unknown) -> "", as projects write it.
QString projectMusicMethod(const QString& engineName);
// "" -> "difference", as the engine names it.
QString engineMusicMethod(const QString& projectMethod);
// What the user sees ("" is the First Way).
QString musicMethodLabel(const QString& method);
// Written in a project's separationModel (demucs: the engine's Demucs model).
QString separationModelFor(const QString& method, const QString& demucs = QStringLiteral("htdemucs_ft"));
// Whether the way needs the Mel-Band RoFormer weights.
bool musicMethodNeedsRoformer(const QString& method);

} // namespace maker
