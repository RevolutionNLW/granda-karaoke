#include "platform/UpdateInstall.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace updateinstall {

namespace {

QString resultPath(const QString& updatesFolder)
{
    return QDir(updatesFolder).filePath(QStringLiteral("update-result.json"));
}

} // namespace

#if defined(Q_OS_WIN)

QString installedLocation()
{
    return QCoreApplication::applicationDirPath();
}

bool canInstallHere(QString* why)
{
    Q_UNUSED(why)
    return true;  // the installer installs for this user, wherever this copy runs from
}

bool prepare(const QString&, const QString&, const QString&, QString*)
{
    return true;
}

bool start(const QString& downloaded, const QByteArray& sha256, const QString& updatesFolder,
           const QString& version, QString* error)
{
    Q_UNUSED(version)
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    // Held open, allowing others only to read, until the installer has
    // started: the file run is the file checked.
    HANDLE file = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(downloaded).utf16()),
                              GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return fail(QStringLiteral("the update could not be opened"));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    DWORD read = 0;
    bool ok = true;
    while ((ok = ReadFile(file, buffer.data(), DWORD(buffer.size()), &read, nullptr)) && read > 0)
        hash.addData(QByteArrayView(buffer.constData(), read));
    if (!ok || hash.result() != sha256) {
        CloseHandle(file);
        return fail(QStringLiteral("the update changed after it was checked"));
    }
    QFile::remove(resultPath(updatesFolder));
    const QStringList arguments = {
        QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART"),
        QStringLiteral("/FKSUPDATE"),
        QStringLiteral("/LOG=%1").arg(QDir::toNativeSeparators(QDir(updatesFolder).filePath(QStringLiteral("install.log")))),
        QStringLiteral("/RESULTFILE=%1").arg(QDir::toNativeSeparators(resultPath(updatesFolder))),
    };
    const bool started = QProcess::startDetached(downloaded, arguments, updatesFolder);
    CloseHandle(file);
    if (!started)
        return fail(QStringLiteral("the installer could not be started"));
    return true;
}

#elif defined(Q_OS_MACOS)

namespace {

// Waits for the program to close, swaps the app, puts the old one back on
// any failure, records the outcome and opens the app.
const char* const kHelper = R"SH(#!/bin/sh
# Frankie's Karaoke Studio update helper (macOS). Arguments: the program's
# process id, the update archive, its SHA-256 (from the signed feed), the
# installed app, the result file, the version, and reopen|none.
pid="$1"; archive="$2"; sha="$3"; target="$4"; result="$5"; version="$6"; reopen="$7"
exec >>"$(dirname "$result")/install.log" 2>&1
echo "$(date): updating $target to $version"
record() { printf '{"version":"%s","installed":%s,"detail":"%s"}\n' "$version" "$1" "$2" > "$result.partial" && mv -f "$result.partial" "$result"; }
reopen_app() { [ "$reopen" = reopen ] && [ -d "$target" ] && open "$target"; }
finish() { rm -rf "$work" "$target.new"; record false "$1"; reopen_app; exit 1; }
i=0
while kill -0 "$pid" 2>/dev/null; do
  i=$((i+1))
  if [ $i -gt 600 ]; then record false "the program did not close"; exit 1; fi
  sleep 0.1
done
# An earlier update interrupted between its two renames: the old app back.
if [ ! -e "$target" ] && [ -d "$target.previous" ]; then mv "$target.previous" "$target"; fi
rm -rf "$target.new"
[ -d "$target" ] || finish "the installed app was not found"
# The archive is checked again now, unpacked afresh into a private folder,
# and the app in it checked again before anything is changed.
actual=$(/usr/bin/shasum -a 256 < "$archive" | /usr/bin/cut -d' ' -f1)
[ "$actual" = "$sha" ] || finish "the update changed after it was checked"
work=$(/usr/bin/mktemp -d "$(dirname "$result")/swap.XXXXXX") || finish "no room to unpack the update"
/usr/bin/ditto -x -k "$archive" "$work" || finish "the update could not be unpacked"
set -- "$work"/?*.app
[ $# -eq 1 ] && [ -d "$1" ] || finish "the update does not hold one app"
new="$1"
[ "$(/usr/bin/plutil -extract CFBundleShortVersionString raw "$new/Contents/Info.plist")" = "$version" ] \
  || finish "the update is not version $version"
/usr/bin/codesign --verify --deep --strict "$new" || finish "the update's app is damaged"
# The new app is copied in full beside the old one, then the two are swapped
# by renaming (the old one is kept until the new one is in place).
/usr/bin/ditto "$new" "$target.new" && /usr/bin/codesign --verify --deep --strict "$target.new" \
  || finish "the new version could not be copied into place"
rm -rf "$target.previous"
mv "$target" "$target.previous" || finish "the old version could not be moved aside"
if ! mv "$target.new" "$target"; then
  mv "$target.previous" "$target"
  finish "the new version could not be put in place"
fi
rm -rf "$target.previous" "$work"
record true ""
reopen_app
exit 0
)SH";

QString bundlePath()
{
    // .../Name.app/Contents/MacOS
    QDir dir(QCoreApplication::applicationDirPath());
    if (!dir.cdUp() || !dir.cdUp() || !dir.absolutePath().endsWith(QLatin1String(".app")))
        return {};
    return dir.absolutePath();
}

bool run(const QString& program, const QStringList& arguments, QString* output = nullptr)
{
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(5 * 60 * 1000) || process.exitStatus() != QProcess::NormalExit
        || process.exitCode() != 0)
        return false;
    if (output)
        *output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    return true;
}

} // namespace

QString installedLocation()
{
    return bundlePath();
}

bool canInstallHere(QString* why)
{
    const QString bundle = bundlePath();
    if (bundle.isEmpty()) {
        if (why)
            *why = QStringLiteral("this copy of the program is not an installed app");
        return false;
    }
    if (!QFileInfo(QFileInfo(bundle).absolutePath()).isWritable() || !QFileInfo(bundle).isWritable()) {
        if (why)
            *why = QStringLiteral("this account cannot change the app where it is installed");
        return false;
    }
    return true;
}

bool prepare(const QString& downloaded, const QString& updatesFolder, const QString& version, QString* error)
{
    QDir folder(QDir(updatesFolder).filePath(QStringLiteral("staged")));
    const auto fail = [error, &folder](const QString& why) {
        folder.removeRecursively();
        if (error)
            *error = why;
        return false;
    };
    folder.removeRecursively();
    if (!QDir().mkpath(folder.absolutePath()))
        return fail(QStringLiteral("the update could not be unpacked"));
    if (!run(QStringLiteral("/usr/bin/ditto"), {QStringLiteral("-x"), QStringLiteral("-k"), downloaded, folder.absolutePath()}))
        return fail(QStringLiteral("the update could not be unpacked"));
    const QStringList apps = folder.entryList({QStringLiteral("*.app")}, QDir::Dirs);
    if (apps.size() != 1)
        return fail(QStringLiteral("the update does not hold one app"));
    const QString app = folder.filePath(apps.first());
    QString shown;
    if (!run(QStringLiteral("/usr/bin/plutil"), {QStringLiteral("-extract"), QStringLiteral("CFBundleShortVersionString"),
                                                 QStringLiteral("raw"), app + QStringLiteral("/Contents/Info.plist")},
             &shown)
        || shown != version)
        return fail(QStringLiteral("the update is not version %1").arg(version));
    if (!run(QStringLiteral("/usr/bin/codesign"), {QStringLiteral("--verify"), QStringLiteral("--deep"),
                                                   QStringLiteral("--strict"), app}))
        return fail(QStringLiteral("the update's app is damaged"));
    folder.removeRecursively();
    return true;
}

bool start(const QString& downloaded, const QByteArray& sha256, const QString& updatesFolder,
           const QString& version, QString* error)
{
    QString why;
    if (!canInstallHere(&why)) {
        if (error)
            *error = why;
        return false;
    }
    return startSwap(downloaded, sha256, bundlePath(), updatesFolder, version, QCoreApplication::applicationPid(),
                     true, error);
}

bool startSwap(const QString& archive, const QByteArray& sha256, const QString& target,
               const QString& updatesFolder, const QString& version, qint64 waitForPid, bool reopen,
               QString* error)
{
    const QString helper = QDir(updatesFolder).filePath(QStringLiteral("install-update.sh"));
    QFile file(helper);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(kHelper) < 0) {
        if (error)
            *error = QStringLiteral("the update helper could not be written");
        return false;
    }
    file.close();
    QFile::remove(resultPath(updatesFolder));
    if (!QProcess::startDetached(QStringLiteral("/bin/sh"),
                                 {helper, QString::number(waitForPid), archive, QString::fromLatin1(sha256.toHex()),
                                  target, resultPath(updatesFolder), version,
                                  reopen ? QStringLiteral("reopen") : QStringLiteral("none")})) {
        if (error)
            *error = QStringLiteral("the update helper could not be started");
        return false;
    }
    return true;
}

#else

QString installedLocation() { return QCoreApplication::applicationDirPath(); }
bool canInstallHere(QString* why)
{
    if (why)
        *why = QStringLiteral("updates are not offered on this system");
    return false;
}
bool prepare(const QString&, const QString&, const QString&, QString* error)
{
    if (error)
        *error = QStringLiteral("updates are not offered on this system");
    return false;
}
bool start(const QString&, const QByteArray&, const QString&, const QString&, QString* error)
{
    if (error)
        *error = QStringLiteral("updates are not offered on this system");
    return false;
}

#endif

} // namespace updateinstall
