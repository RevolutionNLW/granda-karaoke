# Update publishing tools

These tools prepare the small, signed update feed that Frankie's installed
copy reads from the separate public `RevolutionNLW/fks-releases` repository.
Private signing keys stay on the owner's Mac. Windows installers come only
from the three successful jobs in `.github/workflows/windows.yml`.

- `release-key.sh create` creates encrypted primary and offline-backup P-256
  keys. `release-key.sh public <pem>` prints the public point for
  `src/update/UpdateKeys.h`.
- `make-update-manifest.py` writes deterministic, LF-terminated manifest JSON
  and calculates each package's size and SHA-256.
- `publish-update.sh prepare` checks the source tag and Windows CI, refuses a
  downgrade or an installer over 150 MB, signs and verifies the feed, and
  creates a reviewable staging folder without uploading anything.
- `publish-update.sh publish` re-verifies that folder, asks before creating a
  normal GitHub Release, then checks GitHub's live `latest/download` files.
- `publish-update.sh check` verifies and displays the live feed using the
  public keys in the working tree.

See [the owner guide](../../docs/releasing-updates.md) for the exact one-time
setup, normal release procedure, recovery instructions, and commands.
