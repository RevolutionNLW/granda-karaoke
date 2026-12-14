# Releasing updates from the owner's Mac

This is the owner's checklist. The Windows installer is built and tested by
GitHub Actions on Windows. The Mac only downloads that tested installer,
checks it, creates and signs the small update feed, and uploads the finished
files. A private signing key must never be put in the source repository, the
release repository, or GitHub Actions.

The examples use version `0.2.0`. Substitute the version being released.
Run the commands from the source repository's top-level folder.

## One-time setup

Status (2026-12-14): steps 1 and 2 are done. Both keys exist in
`~/.fks-release-keys`, their public halves are in `src/update/UpdateKeys.h`
(primary first, then backup), and the public `RevolutionNLW/fks-releases`
repository exists with a README only. Still to do: move the backup key
offline (below). Nothing has been published.

### 1. Create the two release keys

Run:

```bash
./packaging/update/release-key.sh create
```

The script securely asks you to choose and confirm a passphrase for the
primary key, then a different passphrase for the backup key. It asks for both
once more while OpenSSL reads the encrypted keys and prints their public
halves. The encrypted private files are:

```text
~/.fks-release-keys/primary.pem
~/.fks-release-keys/backup.pem
```

Copy the two quoted public-key lines printed by the script into the `keys`
array in `src/update/UpdateKeys.h`. Keep both lines in the program. Build and
test that change normally before making the first updatable release.

Move `backup.pem` off the Mac after this. Keep it on an encrypted USB stick or
in a secure password manager. It is not a second everyday signing key; it is
the way to make another accepted release if `primary.pem` is lost. Keep the
backup passphrase separately and safely.

To move it offline safely, verify the copy before deleting anything. With an
encrypted USB stick mounted (named `FKSKEYS` here; use your own name):

```bash
cp -p ~/.fks-release-keys/backup.pem /Volumes/FKSKEYS/fks-backup.pem
```

```bash
cmp ~/.fks-release-keys/backup.pem /Volumes/FKSKEYS/fks-backup.pem && echo "copy identical"
```

```bash
./packaging/update/release-key.sh public /Volumes/FKSKEYS/fks-backup.pem
```

The last command asks for the backup passphrase. It must print the second
(BACKUP) line in `src/update/UpdateKeys.h`, beginning `042d05d7`. Only after
all three succeed, and the stick is ejected and stored somewhere safe, remove
the Mac's copy:

```bash
rm ~/.fks-release-keys/backup.pem
```

The file is encrypted, so an older copy in a Time Machine backup is protected
by its passphrase; still keep that passphrase only in your password manager.

The primary file remains encrypted on the owner's Mac. The key script reads
its passphrase without echo and passes it to OpenSSL on a private file
descriptor. Neither script accepts a passphrase on the command line or in an
environment variable. During `prepare`, OpenSSL itself prompts for the
primary key's passphrase.

### 2. Create the public release-files repository

Done 2026-12-14. For reference: on GitHub, create a **public** repository named
`RevolutionNLW/fks-releases`. Give it a README and no application source. This
repository holds only published release files and can stay public if the
source repository later becomes private.

Do not create a release yet. The publishing script creates normal releases;
it deliberately does not create drafts or prereleases, because GitHub's
`releases/latest/download/...` address does not serve those as the live feed.

### 3. Sign in to GitHub CLI

Install GitHub CLI if necessary, then run:

```bash
gh auth login
gh auth status
```

Use the account that can read the source repository's Actions runs and create
releases in `RevolutionNLW/fks-releases`.

## Every release

### 1. Make and tag the source release

Change the project version in `CMakeLists.txt`, for example to `0.2.0`. Finish
the source change, review it, and run the project's normal tests. Then commit,
create the version tag, and push both the commit and tag:

```bash
git add CMakeLists.txt
git commit -m "Release 0.2.0"
git tag v0.2.0
git push origin HEAD
git push origin v0.2.0
```

The tag must exist both locally and on `origin`, and both must name the same
commit. That tagged `src/update/UpdateKeys.h` must contain at least one valid
P-256 public key. `prepare` refuses a build with no key because such a build
could never authenticate a later update.

Never move or delete a release tag once that version is published. Each
signed update file records the commit it was built from, and the next
`prepare` refuses to continue if the published version's tag no longer names
that commit (it reads the keys that installed copies really trust from it).

Write the plain-language release notes in a file, for example:

```bash
mkdir -p "$HOME/FKS-Release-Notes"
open -e "$HOME/FKS-Release-Notes/0.2.0.md"
```

### 2. Prepare and verify the release locally

Run:

```bash
./packaging/update/publish-update.sh prepare 0.2.0 \
  --notes "$HOME/FKS-Release-Notes/0.2.0.md"
```

If the tagged commit has no `windows.yml` run, the script dispatches one and
waits. It requires `build-test`, `package-smoke-test`, and `installer-test` all
to succeed, then downloads the
`FrankiesKaraokeStudio-Setup-x64` artifact. The expected file is
`FrankiesKaraokeStudio-Setup-0.2.0-x64.exe`.

The script then:

- refuses an empty installer or one over 150 MB;
- refuses a version that is not newer than the live update feed;
- writes `fks-update.json` with URLs in the public release-files repository;
- asks OpenSSL for the primary key's passphrase and writes the DER ECDSA
  P-256/SHA-256 signature `fks-update.json.sig`;
- verifies that signature against every public key compiled into the tagged
  build and requires one to match;
- checks every staged file's size and SHA-256 against the manifest; and
- leaves a reviewable folder at `~/FKS-Releases/0.2.0/`, including
  `SUMMARY.txt` and the release notes.

Nothing has been uploaded at this point. Read `SUMMARY.txt`. If desired, copy
the staged Windows installer to a disposable Windows machine and test it
there. Do not test a new release for the first time on Frankie's only working
installation.

If CI was rerun and a particular successful run must be selected, add
`--run <run-id>` to `prepare`. If a Mac application ZIP is available, add an
exactly named `--mac-zip FrankiesKaraokeStudio-0.2.0-macOS-arm64.zip` (or the
`x86_64` equivalent).

### 3. Publish only after reviewing the staged folder

Run:

```bash
./packaging/update/publish-update.sh publish 0.2.0
```

The script rechecks the manifest, signature and package bytes, confirms the
release repository is public, and asks `Continue? [y/N]`. Answer `y` only when
the version and files are correct. It creates a normal release titled
`Frankie's Karaoke Studio 0.2.0`; it is neither a draft nor a prerelease.

After uploading, the script repeatedly downloads the live manifest and
signature through GitHub's `releases/latest/download` addresses. It succeeds
only when both are byte-for-byte identical to the staged files, then prints
the version, notes, URLs and sizes Frankie will see.

## Check the live update feed

At any time, run:

```bash
./packaging/update/publish-update.sh check
```

This downloads the live manifest and signature, verifies them with the public
keys in the working tree's `src/update/UpdateKeys.h`, validates the format the
program accepts, and prints the current version, notes, download URLs and
sizes. It does not install or publish anything.

## What Frankie sees

About eight seconds after the program opens it checks two small signed
files in the background (if automatic checks are on in Settings). The offer
appears only if nothing has been sung yet, no song is playing or paused and
no other window of the program (Settings, the Song Maker, Metadata Review or
a message) is open. When a newer version is available it shows:

> A new version of Frankie's Karaoke Studio is ready (version X).
> Update now? The program will close, update itself and open again in about
> a minute. Your songs, playlists and settings are kept.

with the buttons **Update & Restart** and **Later**. Later changes nothing
(the offer comes back at the next start; Settings > About also has Check for
Updates and Update & Restart). Update & Restart downloads the installer,
verifies its exact size and SHA-256, closes the program normally, and the
installer replaces it. The new copy checks itself before it replaces
anything; if that check fails the old version is never moved. The program
then reopens and says either that it was updated to version X ("Songs,
playlists and settings are as they were") or, in plain words, that the update
could not be installed and the previous version still works. Nothing is
offered while a song is playing or paused, and a failed automatic check is
silent (it is only logged). Songs, playlists, corrections and settings live
outside the program folder and are not replaced.

## If something goes wrong

### A bad release was published

Do not delete it and do not republish an older feed. Fix the problem, increase
the version, and publish a **newer** release through the same procedure. The
program remembers the newest signed version it has seen and deliberately
refuses older feeds, even when their signatures are genuine.

If `publish` reports that the release exists but GitHub's live files did not
become byte-identical, stop. Inspect that release and its assets on GitHub.
Do not create a second release with the same version.

### The primary private key was lost

Retrieve the encrypted offline backup and use it for the next release:

```bash
./packaging/update/publish-update.sh prepare 0.2.1 \
  --notes "$HOME/FKS-Release-Notes/0.2.1.md" \
  --key /path/to/offline/backup.pem
```

The backup signature is accepted because its public half was compiled into
earlier builds. Immediately create a new primary-and-backup pair in a new
directory, add their public halves while retaining the old backup public key,
and ship that key transition in the backup-signed build:

```bash
./packaging/update/release-key.sh create --dir "$HOME/.fks-release-keys-next"
```

`prepare` enforces this order: the new manifest must verify against the keys
of the tagged build AND of the version currently published, so a brand-new
key cannot be used until a release signed with an already-trusted key has
delivered it.

After that transition has reached Frankie's laptop, use the new encrypted
primary for ordinary releases and move the new backup offline. Never remove
the last public key whose private half can still sign a release accepted by
the installed version.

### Windows warns about or blocks the installer

The update-feed signature proves the release came from this project, but it is
not Windows Authenticode code signing. SmartScreen can warn about an unsigned
installer, and Smart App Control can block unsigned executables or bundled
DLLs. A code-signing certificate from a Microsoft-trusted provider (or an
eligible managed signing service) is still strongly recommended. Do not tell
Frankie to weaken Windows security as a routine workaround.

## Size and contents rule

The Song Maker engine and AI model files are never part of an application
update. They are separate optional data. The 150 MB installer ceiling is a
deliberate tripwire for accidentally bundling them; do not raise it merely to
make an unexpectedly large release pass.
