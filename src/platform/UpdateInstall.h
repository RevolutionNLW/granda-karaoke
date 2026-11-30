#pragma once

#include <QByteArray>
#include <QString>

// Putting a downloaded, verified update in place: the platform-specific part
// of Updater.
//
// Windows: the Inno Setup installer is started silently with its own log and
// a result file; it waits for the program to close, installs (keeping the
// previous version if anything fails) and opens the program again.
// macOS: the downloaded ZIP is unpacked and checked once early (version, code
// signature); a small helper then waits for the program to close, checks the
// ZIP's SHA-256 again, unpacks and checks it afresh, copies the new app in
// full beside the old one, swaps the two by renaming, and opens the app. Any
// failure before the swap leaves the old app untouched.
namespace updateinstall {

// Whether this copy of the program can be updated where it is (macOS: inside
// an app bundle in a folder the user may write to). *why: in plain words.
bool canInstallHere(QString* why);

// macOS: unpacks and checks the update (then removes the unpacked copy; the
// helper unpacks it again). Windows: nothing to do. Slow: call off the
// interface thread.
bool prepare(const QString& downloaded, const QString& updatesFolder, const QString& version, QString* error);

// Starts the installer or helper. True: the program must now close.
// downloaded and sha256 (from the signed feed) are checked again right
// before use: on Windows through a handle that lets nothing change the file
// until the installer has started; on macOS by the helper itself, which
// unpacks the archive afresh after the program has closed.
bool start(const QString& downloaded, const QByteArray& sha256, const QString& updatesFolder,
           const QString& version, QString* error);

// The app bundle (macOS) or program folder this copy runs from.
QString installedLocation();

#ifdef Q_OS_MACOS
// start()'s swap for any app and waiting process (tests use their own).
// reopen: open the app afterwards (tests' stand-in apps are not opened).
bool startSwap(const QString& archive, const QByteArray& sha256, const QString& target,
               const QString& updatesFolder, const QString& version, qint64 waitForPid, bool reopen,
               QString* error);
#endif

} // namespace updateinstall
