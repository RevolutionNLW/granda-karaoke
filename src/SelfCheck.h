#pragma once

#include <QString>
#include <QStringList>

// An installation check, run as
//   FrankiesKaraokeStudio --self-check <report.txt> [<song.mp3>]
// It opens no library, playlist or settings database. With no song it is a
// component-only health check: it writes only the report and GStreamer's
// temporary plugin list beside it, and does not open a sound device.
// It checks that the SQLite driver, the data folder and every audio
// component are present and, in a packaged copy, that the audio components
// come from the package itself. Given a song (MP3 with its CDG beside it) it
// plays it silently with a changed Key and Tempo.
namespace selfcheck {

// Returns the process exit code: 0 when every required part works, 2 when
// the report cannot be written (it is never written inside a music folder
// or over the test song).
int run(const QString& reportPath, const QString& songPath, const QStringList& musicFolders);

// For the installer's component-only check, arm this before QApplication is
// constructed so the two-minute bound covers the whole process. Once Qt has
// decoded the command line safely, give it the report path. Normal exits must
// disarm it. The full check with a song never uses this watchdog.
void armProcessWatchdog(int timeoutMs = 120000);
void setProcessWatchdogReportPath(const QString& reportPath);
void disarmProcessWatchdog();

} // namespace selfcheck
