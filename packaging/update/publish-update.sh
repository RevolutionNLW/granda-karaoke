#!/bin/bash

# Prepare, sign, publish and inspect Frankie's Karaoke Studio update feeds.
# Private keys remain on this Mac; Windows installers always come from CI.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MANIFEST_TOOL="$SCRIPT_DIR/make-update-manifest.py"
OPENSSL=/usr/bin/openssl
DEFAULT_REPOSITORY=RevolutionNLW/fks-releases
DEFAULT_KEY="${HOME}/.fks-release-keys/primary.pem"
DEFAULT_KEYS_HEADER=src/update/UpdateKeys.h
MAX_PACKAGE_BYTES=$((150 * 1024 * 1024))
MAX_MANIFEST_BYTES=$((64 * 1024))
MAX_SIGNATURE_BYTES=1024
SPKI_PREFIX=3059301306072a8648ce3d020106082a8648ce3d030107034200

temporary_dir=""
unfinished_stage=""
published_feed_exists=0
published_version=""
published_source=""

cleanup()
{
    if [ -n "$temporary_dir" ] && [ -d "$temporary_dir" ]; then
        /bin/rm -rf -- "$temporary_dir"
    fi
    if [ -n "$unfinished_stage" ] && [ -d "$unfinished_stage" ]; then
        /bin/rm -rf -- "$unfinished_stage"
    fi
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM

die()
{
    echo "publish-update.sh: $*" >&2
    exit 1
}

usage()
{
    cat <<'EOF'
Usage:
  publish-update.sh prepare <version> --notes <file> [--run <id>]
      [--mac-zip <zip>] [--key <pem>] [--repository <owner/name>]
      [--staging <directory>]

  Test-only prepare inputs (use with --skip-git-checks):
      --installer <exe> --keys-header <file> --current-feed <json>
      --published-keys-header <file> --skip-git-checks

  publish-update.sh publish <version> [--staging <directory>]
  publish-update.sh check [--repository <owner/name>]

prepare downloads the tested Windows CI installer unless --installer is used.
Any use of a test override makes that staging folder non-publishable. --key (for
example the offline backup key) is allowed: the signature must still verify
against the keys in the tagged build and in the currently published version.
publish always asks for confirmation and creates a normal, latest GitHub
Release (never a draft or prerelease). --current-feed is a local replacement
for the live feed and exists only so refusal paths can be tested safely.
EOF
}

need_command()
{
    command -v "$1" >/dev/null 2>&1 || die "required command is not installed: $1"
}

validate_version()
{
    case "$1" in
        *[!0-9.]*|.*|*..*|*.) return 1 ;;
    esac
    echo "$1" | /usr/bin/grep -Eq '^(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})$'
}

validate_repository()
{
    python3 - "$1" <<'PY'
import re
import sys

owner, slash, name = sys.argv[1].partition("/")
owner_ok = re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,37}[A-Za-z0-9])?", owner)
name_ok = re.fullmatch(r"[A-Za-z0-9._-]{1,100}", name)
if slash != "/" or not owner_ok or not name_ok or name in {".", ".."}:
    raise SystemExit(1)
PY
}

file_size()
{
    /usr/bin/wc -c < "$1" | /usr/bin/tr -d '[:space:]'
}

sha256_file()
{
    /usr/bin/shasum -a 256 "$1" | /usr/bin/awk '{print $1}'
}

make_temp_dir()
{
    if [ -z "$temporary_dir" ]; then
        temporary_dir=$(/usr/bin/mktemp -d "${TMPDIR:-/tmp}/fks-publish.XXXXXX")
    fi
}

extract_keys()
{
    header=$1
    output=$2
    [ -f "$header" ] || die "keys header does not exist: $header"
    python3 - "$header" "$output" <<'PY'
import pathlib
import re
import sys

text = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
text = re.sub(r"//.*?$|/\*.*?\*/", "", text, flags=re.MULTILINE | re.DOTALL)
array = re.search(r"\bkeys\s*\[\s*\]\s*=\s*\{(.*?)\};", text, flags=re.DOTALL)
text = array.group(1) if array else ""
keys = []
for match in re.finditer(r'["\x27](04[0-9A-Fa-f]{128})["\x27]', text):
    key = match.group(1).lower()
    if key not in keys:
        keys.append(key)
pathlib.Path(sys.argv[2]).write_text("".join(key + "\n" for key in keys), encoding="ascii")
PY
    [ -s "$output" ] || die "$header contains no P-256 release public keys; that build could never accept an update"
}

verify_signature()
{
    manifest=$1
    signature=$2
    keys=$3
    manifest_size=$(file_size "$manifest")
    [ "$manifest_size" -gt 0 ] && [ "$manifest_size" -le "$MAX_MANIFEST_BYTES" ] ||
        die "manifest has an impossible size ($manifest_size bytes)"
    sig_size=$(file_size "$signature")
    [ "$sig_size" -gt 0 ] && [ "$sig_size" -le "$MAX_SIGNATURE_BYTES" ] ||
        die "signature has an impossible size ($sig_size bytes)"

    matched=0
    index=0
    while IFS= read -r key; do
        index=$((index + 1))
        der="$temporary_dir/public-$index.der"
        pem="$temporary_dir/public-$index.pem"
        printf '%s' "$SPKI_PREFIX$key" | /usr/bin/xxd -r -p > "$der"
        "$OPENSSL" pkey -pubin -inform DER -in "$der" -out "$pem" >/dev/null 2>&1 ||
            die "trusted public key $index is not a valid P-256 point"
        if "$OPENSSL" dgst -sha256 -verify "$pem" -signature "$signature" "$manifest" >/dev/null 2>&1; then
            echo "Signature matches trusted release key $index."
            matched=$((matched + 1))
        fi
    done < "$keys"
    [ "$matched" -gt 0 ] || die "signature does not match any public key in the selected UpdateKeys.h"
}

validate_manifest_contract()
{
    manifest=$1
    python3 - "$manifest" "$MAX_MANIFEST_BYTES" <<'PY'
import json
import pathlib
import re
import sys
import urllib.parse

path = pathlib.Path(sys.argv[1])
data = path.read_bytes()
if not data or len(data) > int(sys.argv[2]):
    raise SystemExit("manifest is empty or exceeds the program's 64 KiB limit")
try:
    root = json.loads(data)
except (UnicodeDecodeError, json.JSONDecodeError) as error:
    raise SystemExit(f"manifest is not valid UTF-8 JSON: {error}")
if not isinstance(root, dict):
    raise SystemExit("manifest root is not an object")
if root.get("format") != 1 or isinstance(root.get("format"), bool):
    raise SystemExit("manifest format must be the number 1")
if root.get("product") != "FrankiesKaraokeStudio":
    raise SystemExit("manifest has the wrong product")
version = root.get("version")
if not isinstance(version, str) or not re.fullmatch(r"(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})", version):
    raise SystemExit("manifest has an invalid version")
if not isinstance(root.get("notes"), str) or not isinstance(root.get("released"), str):
    raise SystemExit("manifest notes and released values must be strings")
downloads = root.get("downloads")
if not isinstance(downloads, dict) or not downloads:
    raise SystemExit("manifest has no downloads")
allowed_platforms = {"windows-x64", "macos-arm64", "macos-x86_64"}
allowed_hosts = {"github.com", "objects.githubusercontent.com",
                 "release-assets.githubusercontent.com", "github-releases.githubusercontent.com"}
for platform, entry in downloads.items():
    if platform not in allowed_platforms or not isinstance(entry, dict):
        raise SystemExit(f"manifest has an invalid platform: {platform}")
    parsed = urllib.parse.urlsplit(entry.get("url", ""))
    try:
        port = parsed.port
    except ValueError:
        raise SystemExit(f"{platform} has an invalid URL port")
    if (parsed.scheme != "https" or parsed.hostname not in allowed_hosts or
            port not in (None, 443) or parsed.username or parsed.password or parsed.fragment):
        raise SystemExit(f"{platform} has a download URL the program refuses")
    size = entry.get("size")
    if isinstance(size, bool) or not isinstance(size, int) or size <= 0 or size > 1024 * 1024 * 1024:
        raise SystemExit(f"{platform} has an impossible size")
    digest = entry.get("sha256")
    if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
        raise SystemExit(f"{platform} has an invalid SHA-256")
source = root.get("source", "")
if not isinstance(source, str) or (source and not re.fullmatch(r"[0-9a-f]{40}", source)):
    raise SystemExit("manifest has an invalid source commit")
PY
}

require_manifest_release()
{
    manifest=$1
    expected_version=$2
    expected_repository=$3
    python3 - "$manifest" "$expected_version" "$expected_repository" <<'PY'
import json
import pathlib
import sys
import urllib.parse

root = json.loads(pathlib.Path(sys.argv[1]).read_bytes())
version = sys.argv[2]
repository = sys.argv[3]
if root.get("version") != version:
    raise SystemExit(f"manifest version is {root.get('version')!r}, expected {version}")
prefix = f"/releases/download/v{version}/"
for platform, entry in root["downloads"].items():
    parsed = urllib.parse.urlsplit(entry["url"])
    if parsed.hostname != "github.com" or parsed.path != f"/{repository}{prefix}{pathlib.PurePosixPath(parsed.path).name}":
        raise SystemExit(f"{platform} URL is not a v{version} asset in {repository}")
PY
}

verify_manifest_files()
{
    manifest=$1
    directory=$2
    python3 - "$manifest" "$directory" <<'PY'
import hashlib
import json
import pathlib
import sys
import urllib.parse

root = json.loads(pathlib.Path(sys.argv[1]).read_bytes())
folder = pathlib.Path(sys.argv[2])
for platform, entry in root["downloads"].items():
    name = pathlib.PurePosixPath(urllib.parse.urlsplit(entry["url"]).path).name
    if not name or name != urllib.parse.unquote(name) or "/" in name or "\\" in name:
        raise SystemExit(f"{platform} has an unsafe asset file name")
    path = folder / name
    if not path.is_file():
        raise SystemExit(f"staged asset is missing: {name}")
    size = path.stat().st_size
    if size != entry["size"]:
        raise SystemExit(f"{name} size is {size}, manifest says {entry['size']}")
    digest_hash = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest_hash.update(chunk)
    digest = digest_hash.hexdigest()
    if digest != entry["sha256"]:
        raise SystemExit(f"{name} SHA-256 does not match its manifest entry")
    print(f"Verified {name}: {size} bytes, sha256 {digest}")
PY
}

manifest_version()
{
    python3 - "$1" <<'PY'
import json
import pathlib
import re
import sys

try:
    root = json.loads(pathlib.Path(sys.argv[1]).read_bytes())
except Exception as error:
    raise SystemExit(f"cannot read current update feed: {error}")
version = root.get("version") if isinstance(root, dict) else None
if (root.get("format") != 1 or root.get("product") != "FrankiesKaraokeStudio" or
        not isinstance(version, str) or
        not re.fullmatch(r"(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})", version)):
    raise SystemExit("current update feed has the wrong format, product, or version")
print(version)
PY
}

require_newer_than_feed()
{
    version=$1
    repository=$2
    local_feed=$3
    keys=$4
    current_file="$temporary_dir/current-feed.json"
    published_feed_exists=0
    published_version=""
    published_source=""

    if [ -n "$local_feed" ]; then
        [ -f "$local_feed" ] || die "--current-feed file does not exist: $local_feed"
        /bin/cp "$local_feed" "$current_file"
        echo "Using local current-feed override: $local_feed"
    else
        url="https://github.com/$repository/releases/latest/download/fks-update.json"
        echo "Checking the currently published feed: $url"
        if ! status=$(/usr/bin/curl -L -sS -o "$current_file" -w '%{http_code}' "$url"); then
            die "could not fetch the currently published update feed"
        fi
        case "$status" in
            200)
                current_signature="$temporary_dir/current-feed.json.sig"
                if ! signature_status=$(/usr/bin/curl -L -sS -o "$current_signature" -w '%{http_code}' \
                        "https://github.com/$repository/releases/latest/download/fks-update.json.sig"); then
                    die "could not fetch the currently published update signature"
                fi
                [ "$signature_status" = 200 ] ||
                    die "fetching the currently published update signature returned HTTP $signature_status"
                verify_signature "$current_file" "$current_signature" "$keys"
                ;;
            404)
                echo "No published feed exists yet (HTTP 404); this will be the first release."
                return
                ;;
            *) die "fetching the currently published feed returned HTTP $status" ;;
        esac
    fi

    current_size=$(file_size "$current_file")
    [ "$current_size" -gt 0 ] && [ "$current_size" -le "$MAX_MANIFEST_BYTES" ] ||
        die "current update feed has an impossible size"
    current_version=$(manifest_version "$current_file") || die "could not validate the current update feed"
    if ! python3 - "$version" "$current_version" <<'PY'
import sys
new = tuple(map(int, sys.argv[1].split(".")))
old = tuple(map(int, sys.argv[2].split(".")))
raise SystemExit(0 if new > old else 1)
PY
    then
        die "version $version is not newer than the currently published version $current_version"
    fi
    published_feed_exists=1
    published_version=$current_version
    published_source=$(python3 - "$current_file" <<'PY'
import json, sys
print(json.load(open(sys.argv[1], encoding="utf-8")).get("source", ""))
PY
) || die "could not read the current update feed's source commit"
    echo "Version $version is newer than published version $current_version."
}

tag_commit_on_origin()
{
    local version=$1
    local tag="v$version"
    local local_commit remote_lines remote_commit
    local_commit=$(git rev-parse --verify "refs/tags/$tag^{commit}" 2>/dev/null) ||
        die "local source tag $tag does not exist"
    remote_lines=$(git ls-remote --tags origin "refs/tags/$tag" "refs/tags/$tag^{}") ||
        die "could not check source tag $tag on origin"
    remote_commit=$(printf '%s\n' "$remote_lines" | /usr/bin/awk '/\^\{\}$/ {print $1; found=1} END {if (!found && NR) print first} NR==1 {first=$1}' | /usr/bin/head -1)
    [ -n "$remote_commit" ] || die "source tag $tag does not exist on origin"
    [ "$remote_commit" = "$local_commit" ] ||
        die "local source tag $tag ($local_commit) and origin tag ($remote_commit) differ"
    printf '%s\n' "$local_commit"
}

require_tag_repository()
{
    local version=$1
    local repository=$2
    local cmake_file="$temporary_dir/tag-CMakeLists-$version.txt"
    local workflow_file="$temporary_dir/tag-windows-$version.yml"
    git show "v$version:CMakeLists.txt" > "$cmake_file" ||
        die "cannot read CMakeLists.txt from source tag v$version"
    git show "v$version:.github/workflows/windows.yml" > "$workflow_file" ||
        die "cannot read .github/workflows/windows.yml from source tag v$version"
    python3 - "$cmake_file" "$workflow_file" "$repository" <<'PY'
import pathlib
import re
import sys

cmake = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
workflow = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")
requested = sys.argv[3]
match = re.search(
    r"set\s*\(\s*FKS_UPDATE_REPOSITORY\s+[\"']([^\"']+)[\"']\s+CACHE\s+STRING\b",
    cmake,
    flags=re.IGNORECASE | re.DOTALL,
)
if not match:
    raise SystemExit("tagged CMakeLists.txt has no literal FKS_UPDATE_REPOSITORY default")
tagged = match.group(1)
if requested != tagged:
    raise SystemExit(
        f"release repository {requested} differs from tagged FKS_UPDATE_REPOSITORY {tagged}"
    )
values = []
pattern = re.compile(
    r"-DFKS_UPDATE_REPOSITORY(?:\s*=\s*|=)(?:\"([^\"]*)\"|'([^']*)'|([^\s\\]+))"
)
for found in pattern.finditer(workflow):
    values.append(next(value for value in found.groups() if value is not None))
different = [value for value in values if value != tagged]
if different:
    raise SystemExit(
        "tagged windows.yml passes a different FKS_UPDATE_REPOSITORY: "
        + ", ".join(different)
    )
print(tagged)
PY
}

verify_with_published_keys()
{
    local manifest=$1
    local signature=$2
    local header_override=${3:-}
    [ "$published_feed_exists" -eq 1 ] || return 0
    local header="$temporary_dir/published-$published_version-UpdateKeys.h"
    if [ -n "$header_override" ]; then
        [ -f "$header_override" ] || die "published-version keys header does not exist: $header_override"
        /bin/cp "$header_override" "$header"
    elif [ -n "$published_source" ]; then
        # The live, signature-checked manifest names the commit it was built
        # from: its keys are what installed copies of that version trust.
        local tag_commit
        tag_commit=$(tag_commit_on_origin "$published_version")
        [ "$tag_commit" = "$published_source" ] ||
            die "source tag v$published_version ($tag_commit) no longer names the published build ($published_source); release tags must never be moved"
        git show "$published_source:$DEFAULT_KEYS_HEADER" > "$header" ||
            die "cannot read $DEFAULT_KEYS_HEADER from published source commit $published_source"
    else
        tag_commit_on_origin "$published_version" >/dev/null
        git show "v$published_version:$DEFAULT_KEYS_HEADER" > "$header" ||
            die "cannot read $DEFAULT_KEYS_HEADER from currently published source tag v$published_version"
    fi
    local keys="$temporary_dir/published-$published_version-keys.txt"
    extract_keys "$header" "$keys"
    echo "Checking that published version $published_version trusts this signature."
    verify_signature "$manifest" "$signature" "$keys"
}

resolve_tag_and_header()
{
    version=$1
    skip_git=$2
    keys_override=$3
    output_header=$4

    if [ "$skip_git" -eq 1 ]; then
        if commit_value=$(git rev-parse HEAD 2>/dev/null); then
            :
        else
            commit_value=test-override
        fi
        [ -n "$keys_override" ] || die "--skip-git-checks requires --keys-header"
        /bin/cp "$keys_override" "$output_header"
        printf '%s\n' "$commit_value"
        return
    fi

    [ -z "$keys_override" ] || die "--keys-header is test-only; use it with --skip-git-checks"
    commit_value=$(tag_commit_on_origin "$version")
    git show "v$version:$DEFAULT_KEYS_HEADER" > "$output_header" ||
        die "$DEFAULT_KEYS_HEADER does not exist at v$version"
    printf '%s\n' "$commit_value"
}

inspect_ci_run()
{
    local run_id=$1
    local commit_value=$2
    local run_json=$3
    gh run view "$run_id" --json databaseId,headSha,status,conclusion,url,jobs,workflowName > "$run_json" ||
        die "could not inspect Windows CI run $run_id"
    python3 - "$run_json" "$commit_value" <<'PY'
import json
import pathlib
import sys

run = json.loads(pathlib.Path(sys.argv[1]).read_text())
if run.get("headSha") != sys.argv[2]:
    raise SystemExit(f"selected CI run is for {run.get('headSha')}, not tagged commit {sys.argv[2]}")
if run.get("status") != "completed" or run.get("conclusion") != "success":
    raise SystemExit("selected CI run is not completed successfully")
jobs = {job.get("name"): job.get("conclusion") for job in run.get("jobs", [])}
required = ("build-test", "package-smoke-test", "installer-test")
bad = [f"{name}={jobs.get(name, 'missing')}" for name in required if jobs.get(name) != "success"]
if bad:
    raise SystemExit("required Windows CI jobs did not all succeed: " + ", ".join(bad))
print(run["url"])
PY
}

find_or_run_ci()
{
    version=$1
    commit_value=$2
    requested_run=$3
    download_dir=$4

    run_id=$requested_run
    if [ -z "$run_id" ]; then
        list_json="$temporary_dir/run-list.json"
        gh run list --workflow windows.yml --commit "$commit_value" --limit 30 \
            --json databaseId,headSha,status,conclusion,createdAt > "$list_json" ||
            die "could not list Windows CI runs"
        # The newest successful run for this commit; else the newest one still
        # running (watched below); else none (a new run is dispatched).
        run_id=$(python3 - "$list_json" "$commit_value" <<'PY'
import json
import pathlib
import sys
runs = [run for run in json.loads(pathlib.Path(sys.argv[1]).read_text())
        if run.get("headSha") == sys.argv[2]]
runs.sort(key=lambda run: run.get("createdAt", ""), reverse=True)
chosen = next((run for run in runs
               if run.get("status") == "completed" and run.get("conclusion") == "success"), None)
if chosen is None:
    chosen = next((run for run in runs if run.get("status") != "completed"), None)
if chosen is not None:
    print(chosen["databaseId"])
PY
        )
    fi

    if [ -z "$run_id" ]; then
        echo "No windows.yml run exists for $commit_value; dispatching one for v$version."
        gh workflow run windows.yml --ref "v$version" || die "could not dispatch windows.yml"
        attempts=0
        while [ "$attempts" -lt 60 ] && [ -z "$run_id" ]; do
            /bin/sleep 2
            run_id=$(gh run list --workflow windows.yml --commit "$commit_value" --event workflow_dispatch \
                --limit 10 --json databaseId,headSha,status \
                --jq ".[] | select(.headSha == \"$commit_value\" and .status != \"completed\") | .databaseId" |
                /usr/bin/head -1)
            attempts=$((attempts + 1))
        done
        [ -n "$run_id" ] || die "windows.yml was dispatched but its run did not appear within two minutes"
    fi

    echo "Waiting for Windows CI run $run_id."
    gh run watch "$run_id" --exit-status || die "Windows CI run $run_id did not succeed"
    run_json="$temporary_dir/run.json"
    run_url=$(inspect_ci_run "$run_id" "$commit_value" "$run_json") ||
        die "Windows CI run $run_id is not a releasable run"

    /bin/mkdir -p "$download_dir"
    gh run download "$run_id" --name FrankiesKaraokeStudio-Setup-x64 --dir "$download_dir" ||
        die "could not download the FrankiesKaraokeStudio-Setup-x64 artifact"
    installer_found=$(/usr/bin/find "$download_dir" -type f -name "FrankiesKaraokeStudio-Setup-$version-x64.exe" -print)
    count=$(printf '%s\n' "$installer_found" | /usr/bin/sed '/^$/d' | /usr/bin/wc -l | /usr/bin/tr -d '[:space:]')
    [ "$count" -eq 1 ] || die "CI artifact must contain exactly FrankiesKaraokeStudio-Setup-$version-x64.exe"

    printf '%s\n%s\n%s\n' "$installer_found" "$run_id" "$run_url"
}

write_metadata()
{
    output=$1
    version=$2
    repository=$3
    commit_value=$4
    run_id=$5
    run_url=$6
    installer_name=$7
    mac_name=$8
    installer_sha256=$9
    publishable=${10}
    signing_key=${11}
    shift 11
    python3 - "$output" "$version" "$repository" "$commit_value" "$run_id" "$run_url" \
        "$installer_name" "$mac_name" "$installer_sha256" "$publishable" "$signing_key" "$@" <<'PY'
import json
import pathlib
import sys
keys = ("version", "repository", "commit", "run_id", "run_url", "installer", "mac_zip",
        "installer_sha256")
value = dict(zip(keys, sys.argv[2:10]))
value["publishable"] = sys.argv[10] == "true"
value["signing_key"] = sys.argv[11]
value["overrides"] = sys.argv[12:]
pathlib.Path(sys.argv[1]).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8", newline="\n")
PY
}

metadata_field()
{
    python3 - "$1" "$2" <<'PY'
import json
import pathlib
import sys
value = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
field = value.get(sys.argv[2], "")
if not isinstance(field, str):
    raise SystemExit("invalid staged release metadata")
print(field)
PY
}

metadata_publishable()
{
    python3 - "$1" <<'PY'
import json
import pathlib
import sys

value = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
publishable = value.get("publishable")
if not isinstance(publishable, bool):
    raise SystemExit("staged release metadata has no valid publishable marker")
print("true" if publishable else "false")
PY
}

write_summary()
{
    directory=$1
    version=$2
    repository=$3
    commit_value=$4
    run_url=$5
    shift 5
    {
        echo "Frankie's Karaoke Studio update release"
        echo "Version: $version"
        echo "Source commit: $commit_value"
        echo "Windows CI run: $run_url"
        echo "Release repository: $repository"
        echo
        echo "Published files:"
        for path in "$@"; do
            name=$(basename "$path")
            echo "  $name"
            echo "    size: $(file_size "$path") bytes"
            echo "    sha256: $(sha256_file "$path")"
        done
    } > "$directory/SUMMARY.txt"
}

prepare_release()
{
    [ "$#" -ge 1 ] || die "prepare needs a version"
    version=$1
    shift
    validate_version "$version" || die "version must be three whole numbers, such as 0.2.0"

    notes_file=""
    requested_run=""
    mac_zip=""
    installer_override=""
    key_file="$DEFAULT_KEY"
    keys_override=""
    repository="$DEFAULT_REPOSITORY"
    staging="${HOME}/FKS-Releases/$version"
    skip_git=0
    current_feed=""
    published_keys_override=""
    override_names=()
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --notes) [ "$#" -ge 2 ] || die "--notes needs a file"; notes_file=$2; shift 2 ;;
            --run) [ "$#" -ge 2 ] || die "--run needs an id"; requested_run=$2; shift 2 ;;
            --mac-zip) [ "$#" -ge 2 ] || die "--mac-zip needs a file"; mac_zip=$2; shift 2 ;;
            --installer) [ "$#" -ge 2 ] || die "--installer needs a file"; installer_override=$2; override_names+=(--installer); shift 2 ;;
            --key) [ "$#" -ge 2 ] || die "--key needs a PEM file"; key_file=$2; shift 2 ;;
            --keys-header) [ "$#" -ge 2 ] || die "--keys-header needs a file"; keys_override=$2; override_names+=(--keys-header); shift 2 ;;
            --repository) [ "$#" -ge 2 ] || die "--repository needs owner/name"; repository=$2; shift 2 ;;
            --staging) [ "$#" -ge 2 ] || die "--staging needs a directory"; staging=$2; shift 2 ;;
            --current-feed) [ "$#" -ge 2 ] || die "--current-feed needs a file"; current_feed=$2; override_names+=(--current-feed); shift 2 ;;
            --published-keys-header) [ "$#" -ge 2 ] || die "--published-keys-header needs a file"; published_keys_override=$2; override_names+=(--published-keys-header); shift 2 ;;
            --skip-git-checks) skip_git=1; override_names+=(--skip-git-checks); shift ;;
            *) die "unknown prepare argument: $1" ;;
        esac
    done

    [ -n "$notes_file" ] && [ -f "$notes_file" ] || die "prepare needs --notes <file>"
    [ -f "$key_file" ] || die "release private key does not exist: $key_file"
    validate_repository "$repository" || die "repository must be a GitHub owner/name"
    if [ -n "$installer_override" ] || [ -n "$keys_override" ] || [ -n "$current_feed" ] ||
       [ -n "$published_keys_override" ]; then
        [ "$skip_git" -eq 1 ] ||
            die "--installer, --keys-header, --current-feed and --published-keys-header are test-only and require --skip-git-checks"
    fi
    [ ! -e "$staging" ] || die "staging path already exists; refusing to mix releases: $staging"

    need_command python3
    need_command git
    need_command curl
    make_temp_dir
    tag_header="$temporary_dir/UpdateKeys.h"
    commit_value=$(resolve_tag_and_header "$version" "$skip_git" "$keys_override" "$tag_header")
    if [ "$skip_git" -eq 0 ]; then
        tagged_repository=$(require_tag_repository "$version" "$repository") ||
            die "the release repository does not match source tag v$version"
        [ "$tagged_repository" = "$repository" ] || die "tagged release repository mismatch"
    fi
    keys_file="$temporary_dir/release-keys.txt"
    extract_keys "$tag_header" "$keys_file"
    echo "Found $(/usr/bin/wc -l < "$keys_file" | /usr/bin/tr -d '[:space:]') release public key(s) in the build's UpdateKeys.h."

    if [ -n "$installer_override" ]; then
        [ -f "$installer_override" ] || die "installer does not exist: $installer_override"
        installer=$installer_override
        run_id=test-override
        run_url="local test installer (CI bypassed)"
    else
        need_command gh
        ci_values=$(find_or_run_ci "$version" "$commit_value" "$requested_run" "$temporary_dir/ci-artifact")
        installer=$(printf '%s\n' "$ci_values" | /usr/bin/tail -3 | /usr/bin/head -1)
        run_id=$(printf '%s\n' "$ci_values" | /usr/bin/tail -2 | /usr/bin/head -1)
        run_url=$(printf '%s\n' "$ci_values" | /usr/bin/tail -1)
    fi

    expected_installer="FrankiesKaraokeStudio-Setup-$version-x64.exe"
    [ "$(basename "$installer")" = "$expected_installer" ] ||
        die "installer must be named $expected_installer"
    installer_size=$(file_size "$installer")
    [ "$installer_size" -gt 0 ] || die "installer is empty"
    [ "$installer_size" -le "$MAX_PACKAGE_BYTES" ] ||
        die "installer is $installer_size bytes; refusing anything over 150 MB (AI models and the Song Maker engine do not belong in an update)"
    installer_sha256=$(sha256_file "$installer")

    mac_platform=""
    if [ -n "$mac_zip" ]; then
        [ -f "$mac_zip" ] || die "Mac ZIP does not exist: $mac_zip"
        case "$(basename "$mac_zip")" in
            "FrankiesKaraokeStudio-$version-macOS-arm64.zip") mac_platform=macos-arm64 ;;
            "FrankiesKaraokeStudio-$version-macOS-x86_64.zip") mac_platform=macos-x86_64 ;;
            *) die "Mac ZIP name must include the version and end in macOS-arm64.zip or macOS-x86_64.zip" ;;
        esac
        [ "$(file_size "$mac_zip")" -gt 0 ] || die "Mac ZIP is empty"
    fi

    require_newer_than_feed "$version" "$repository" "$current_feed" "$keys_file"

    stage_parent=$(dirname "$staging")
    /bin/mkdir -p "$stage_parent"
    unfinished_stage=$(/usr/bin/mktemp -d "$stage_parent/.fks-$version.XXXXXX")
    /bin/cp "$installer" "$unfinished_stage/$expected_installer"
    if [ -n "$mac_zip" ]; then
        mac_name=$(basename "$mac_zip")
        /bin/cp "$mac_zip" "$unfinished_stage/$mac_name"
    else
        mac_name=""
    fi
    /bin/cp "$notes_file" "$unfinished_stage/RELEASE-NOTES.md"

    notes=$(<"$notes_file")
    manifest_args=(
        --version "$version"
        --tag "v$version"
        --notes "$notes"
        --released "$(/bin/date -u +%Y-%m-%d)"
        --repository "$repository"
        --file "windows-x64=$unfinished_stage/$expected_installer"
        --output "$unfinished_stage/fks-update.json"
    )
    if printf '%s\n' "$commit_value" | /usr/bin/grep -Eq '^[0-9a-f]{40}$'; then
        manifest_args+=(--source-commit "$commit_value")
    fi
    if [ -n "$mac_platform" ]; then
        manifest_args+=(--file "$mac_platform=$unfinished_stage/$mac_name")
    fi
    python3 "$MANIFEST_TOOL" "${manifest_args[@]}"

    manifest_size=$(file_size "$unfinished_stage/fks-update.json")
    [ "$manifest_size" -le "$MAX_MANIFEST_BYTES" ] || die "generated manifest exceeds the program's 64 KiB limit"
    echo "Signing exact manifest bytes with $key_file (OpenSSL may ask for its passphrase)."
    "$OPENSSL" dgst -sha256 -sign "$key_file" \
        -out "$unfinished_stage/fks-update.json.sig" "$unfinished_stage/fks-update.json" ||
        die "OpenSSL could not sign the update manifest"

    validate_manifest_contract "$unfinished_stage/fks-update.json" || die "generated manifest does not match the program's format"
    require_manifest_release "$unfinished_stage/fks-update.json" "$version" "$repository" ||
        die "generated manifest points at the wrong release"
    verify_signature "$unfinished_stage/fks-update.json" "$unfinished_stage/fks-update.json.sig" "$keys_file"
    verify_with_published_keys "$unfinished_stage/fks-update.json" \
        "$unfinished_stage/fks-update.json.sig" "$published_keys_override"
    verify_manifest_files "$unfinished_stage/fks-update.json" "$unfinished_stage"
    publishable=true
    if [ "${#override_names[@]}" -gt 0 ]; then
        publishable=false
    fi
    write_metadata "$unfinished_stage/.release-metadata.json" "$version" "$repository" "$commit_value" \
        "$run_id" "$run_url" "$expected_installer" "$mac_name" "$installer_sha256" \
        "$publishable" "$key_file" ${override_names[@]+"${override_names[@]}"}

    published_files=(
        "$unfinished_stage/$expected_installer"
    )
    if [ -n "$mac_name" ]; then
        published_files+=("$unfinished_stage/$mac_name")
    fi
    published_files+=("$unfinished_stage/fks-update.json" "$unfinished_stage/fks-update.json.sig")
    write_summary "$unfinished_stage" "$version" "$repository" "$commit_value" "$run_url" "${published_files[@]}"

    /bin/mv "$unfinished_stage" "$staging"
    unfinished_stage=""
    echo
    echo "Prepared and verified release $version in: $staging"
    echo "Nothing was uploaded. Review SUMMARY.txt and optionally test the staged installer."
}

print_manifest()
{
    python3 - "$1" <<'PY'
import json
import pathlib
import sys
root = json.loads(pathlib.Path(sys.argv[1]).read_bytes())
print(f"Version: {root['version']}")
print(f"Released: {root.get('released', '')}")
print("Notes:")
print(root.get("notes", "") or "(none)")
print("Downloads:")
for platform, entry in root["downloads"].items():
    print(f"  {platform}: {entry['url']}")
    print(f"    {entry['size']} bytes")
PY
}

require_release_tag_absent()
{
    local repository=$1
    local version=$2
    local error_file="$temporary_dir/release-tag-$version.err"
    if gh api "repos/$repository/releases/tags/v$version" --silent 2>"$error_file"; then
        die "release repository $repository already has a release for tag v$version"
    fi
    if ! /usr/bin/grep -Eqi 'HTTP 404|Not Found' "$error_file"; then
        die "could not confirm that release tag v$version is unused in $repository: $(<"$error_file")"
    fi
}

recheck_live_release()
{
    local version=$1
    local repository=$2
    local keys=$3
    local manifest=$4
    local signature=$5
    require_newer_than_feed "$version" "$repository" "" "$keys"
    verify_with_published_keys "$manifest" "$signature" ""
}

publish_release()
{
    [ "$#" -ge 1 ] || die "publish needs a version"
    version=$1
    shift
    validate_version "$version" || die "version must be three whole numbers, such as 0.2.0"
    staging="${HOME}/FKS-Releases/$version"
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --staging) [ "$#" -ge 2 ] || die "--staging needs a directory"; staging=$2; shift 2 ;;
            *) die "unknown publish argument: $1" ;;
        esac
    done

    need_command python3
    [ -d "$staging" ] || die "staged release does not exist: $staging"
    metadata="$staging/.release-metadata.json"
    [ -f "$metadata" ] || die "staged release has no .release-metadata.json; run prepare again"
    publishable=$(metadata_publishable "$metadata") || die "staged release metadata is invalid"
    [ "$publishable" = true ] ||
        die "staged release is marked publishable:false because prepare used an override; prepare a real release from the tagged CI build"

    staged_version=$(metadata_field "$metadata" version)
    [ "$staged_version" = "$version" ] || die "staged version is $staged_version, not $version"
    repository=$(metadata_field "$metadata" repository)
    validate_repository "$repository" || die "staged repository is invalid"
    staged_commit=$(metadata_field "$metadata" commit)
    run_id=$(metadata_field "$metadata" run_id)
    staged_run_url=$(metadata_field "$metadata" run_url)
    installer_name=$(metadata_field "$metadata" installer)
    mac_name=$(metadata_field "$metadata" mac_zip)
    recorded_installer_sha256=$(metadata_field "$metadata" installer_sha256)
    [ -f "$staging/RELEASE-NOTES.md" ] || die "staged release notes are missing"
    [ -f "$staging/$installer_name" ] || die "staged installer is missing"
    [ -z "$mac_name" ] || [ -f "$staging/$mac_name" ] || die "staged Mac ZIP is missing"
    [ "$installer_name" = "FrankiesKaraokeStudio-Setup-$version-x64.exe" ] ||
        die "staged installer name does not carry version $version"
    installer_size=$(file_size "$staging/$installer_name")
    [ "$installer_size" -gt 0 ] && [ "$installer_size" -le "$MAX_PACKAGE_BYTES" ] ||
        die "staged installer is empty or over the 150 MB release limit"
    actual_installer_sha256=$(sha256_file "$staging/$installer_name")
    [ "$actual_installer_sha256" = "$recorded_installer_sha256" ] ||
        die "staged installer SHA-256 differs from the value recorded by prepare"

    need_command git
    need_command gh
    need_command curl
    make_temp_dir
    current_commit=$(tag_commit_on_origin "$version")
    [ "$current_commit" = "$staged_commit" ] ||
        die "source tag v$version now names $current_commit, but prepare staged commit $staged_commit"
    tagged_repository=$(require_tag_repository "$version" "$repository") ||
        die "the staged repository does not match source tag v$version"
    [ "$tagged_repository" = "$repository" ] || die "tagged release repository mismatch"
    case "$run_id" in
        ''|*[!0-9]*) die "staged CI run ID is invalid" ;;
    esac
    current_run_url=$(inspect_ci_run "$run_id" "$staged_commit" "$temporary_dir/publish-run.json") ||
        die "staged Windows CI run $run_id is no longer releasable"
    [ "$current_run_url" = "$staged_run_url" ] ||
        die "staged Windows CI run URL differs from GitHub's current record"

    tag_header="$temporary_dir/UpdateKeys.h"
    git show "v$version:$DEFAULT_KEYS_HEADER" > "$tag_header" ||
        die "cannot read $DEFAULT_KEYS_HEADER from tag v$version"
    keys_file="$temporary_dir/release-keys.txt"
    extract_keys "$tag_header" "$keys_file"
    validate_manifest_contract "$staging/fks-update.json" || die "staged manifest is invalid"
    require_manifest_release "$staging/fks-update.json" "$version" "$repository" ||
        die "staged manifest points at the wrong release"
    verify_signature "$staging/fks-update.json" "$staging/fks-update.json.sig" "$keys_file"
    verify_manifest_files "$staging/fks-update.json" "$staging"

    visibility=$(gh repo view "$repository" --json visibility --jq .visibility) ||
        die "cannot inspect release repository $repository"
    [ "$visibility" = PUBLIC ] || die "release repository $repository is not public"
    require_release_tag_absent "$repository" "$version"
    recheck_live_release "$version" "$repository" "$keys_file" \
        "$staging/fks-update.json" "$staging/fks-update.json.sig"

    echo
    echo "About to publish version $version as a normal public release in $repository."
    echo "This is not a draft or prerelease, and it will become the latest update feed."
    printf 'Continue? [y/N] '
    IFS= read -r answer
    case "$answer" in
        y|Y|yes|YES|Yes) ;;
        *) die "publication cancelled; no release was created" ;;
    esac

    assets=(
        "$staging/$installer_name"
        "$staging/fks-update.json"
        "$staging/fks-update.json.sig"
    )
    if [ -n "$mac_name" ]; then
        assets+=("$staging/$mac_name")
    fi
    require_release_tag_absent "$repository" "$version"
    recheck_live_release "$version" "$repository" "$keys_file" \
        "$staging/fks-update.json" "$staging/fks-update.json.sig"
    gh release create "v$version" "${assets[@]}" -R "$repository" \
        --title "Frankie's Karaoke Studio $version" \
        --notes-file "$staging/RELEASE-NOTES.md" --latest ||
        die "GitHub release creation failed"

    live_manifest="$temporary_dir/live-manifest.json"
    live_signature="$temporary_dir/live-manifest.json.sig"
    verified=0
    attempt=1
    while [ "$attempt" -le 6 ]; do
        if /usr/bin/curl -fL -sS -o "$live_manifest" \
                "https://github.com/$repository/releases/latest/download/fks-update.json" &&
           /usr/bin/curl -fL -sS -o "$live_signature" \
                "https://github.com/$repository/releases/latest/download/fks-update.json.sig" &&
           /usr/bin/cmp -s "$live_manifest" "$staging/fks-update.json" &&
           /usr/bin/cmp -s "$live_signature" "$staging/fks-update.json.sig"; then
            verified=1
            break
        fi
        echo "Latest-release files are not visible yet (attempt $attempt of 6); waiting for GitHub's CDN."
        /bin/sleep 5
        attempt=$((attempt + 1))
    done
    [ "$verified" -eq 1 ] ||
        die "release exists, but latest/download did not become byte-identical; inspect the GitHub release before doing anything else"

    echo
    echo "Published version $version. The live manifest and signature are byte-identical to the staged files."
    echo "Frankie's copy will see:"
    print_manifest "$live_manifest"
}

check_release()
{
    repository="$DEFAULT_REPOSITORY"
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --repository) [ "$#" -ge 2 ] || die "--repository needs owner/name"; repository=$2; shift 2 ;;
            *) die "unknown check argument: $1" ;;
        esac
    done
    validate_repository "$repository" || die "repository must be a GitHub owner/name"
    need_command curl
    make_temp_dir
    manifest="$temporary_dir/live-fks-update.json"
    signature="$temporary_dir/live-fks-update.json.sig"
    /usr/bin/curl -fL -sS -o "$manifest" \
        "https://github.com/$repository/releases/latest/download/fks-update.json" ||
        die "could not download the live update feed"
    /usr/bin/curl -fL -sS -o "$signature" \
        "https://github.com/$repository/releases/latest/download/fks-update.json.sig" ||
        die "could not download the live update signature"
    keys="$temporary_dir/release-keys.txt"
    extract_keys "$DEFAULT_KEYS_HEADER" "$keys"
    verify_signature "$manifest" "$signature" "$keys"
    validate_manifest_contract "$manifest" || die "live manifest does not match the program's format"
    echo "Live update feed is valid:"
    print_manifest "$manifest"
}

[ "$#" -ge 1 ] || { usage >&2; exit 2; }
command=$1
shift
case "$command" in
    prepare) prepare_release "$@" ;;
    publish) publish_release "$@" ;;
    check) check_release "$@" ;;
    -h|--help) usage ;;
    *) usage >&2; die "unknown command: $command" ;;
esac
