#!/bin/bash

# Creates and inspects the two offline release-signing keys. This deliberately
# uses macOS's /usr/bin/openssl (LibreSSL on current macOS), rather than relying
# on a Homebrew installation.
set -euo pipefail

OPENSSL=/usr/bin/openssl
DEFAULT_KEY_DIR="${HOME}/.fks-release-keys"
key_dir="$DEFAULT_KEY_DIR"

die()
{
    echo "release-key.sh: $*" >&2
    exit 1
}

usage()
{
    cat <<'EOF'
Usage:
  release-key.sh create [--dir <directory>]
  release-key.sh public <pem> [--dir <directory>]

"create" writes encrypted primary.pem and backup.pem files. The script reads
each passphrase without echo and gives it to OpenSSL on a private file
descriptor; passphrases are never accepted as arguments or read from
environment variables. --dir changes the create destination and is mainly
useful for an isolated test.
EOF
}

read_passphrase_once()
{
    prompt=$1
    printf '%s' "$prompt" >&2
    IFS= read -r -s secret_passphrase || die "could not read a passphrase"
    printf '\n' >&2
    [ -n "$secret_passphrase" ] || die "passphrase must not be empty"
}

read_new_passphrase()
{
    label=$1
    read_passphrase_once "Passphrase for the $label key: "
    first_passphrase=$secret_passphrase
    read_passphrase_once "Type it again: "
    [ "$first_passphrase" = "$secret_passphrase" ] || die "the two passphrases did not match"
    secret_passphrase=$first_passphrase
    first_passphrase=""
}

public_hex()
{
    pem=$1
    [ -f "$pem" ] || die "key file does not exist: $pem"
    read_passphrase_once "Passphrase for $pem: "

    # A P-256 SubjectPublicKeyInfo DER value ends in the 65-byte uncompressed
    # point. Requiring the complete standard prefix also rejects another curve.
    der_hex=$(
        "$OPENSSL" ec -in "$pem" -passin fd:3 -pubout -conv_form uncompressed -outform DER 3<<<"$secret_passphrase" |
            /usr/bin/xxd -p | /usr/bin/tr -d '\n'
    ) || die "could not read $pem (wrong passphrase or not an EC private key)"
    secret_passphrase=""
    prefix=3059301306072a8648ce3d020106082a8648ce3d030107034200
    case "$der_hex" in
        "$prefix"04*) ;;
        *) die "$pem is not an uncompressed P-256 key" ;;
    esac
    point=${der_hex#"$prefix"}
    [ "${#point}" -eq 130 ] || die "$pem has an invalid P-256 public point"
    case "$point" in *[!0-9a-f]*) die "$pem has a malformed public point" ;; esac
    printf '%s\n' "$point"
}

create_keys()
{
    umask 077
    if [ -e "$key_dir" ] && [ ! -d "$key_dir" ]; then
        die "$key_dir already exists and is not a directory"
    fi
    /bin/mkdir -p "$key_dir"
    /bin/chmod 700 "$key_dir"

    primary="$key_dir/primary.pem"
    backup="$key_dir/backup.pem"
    [ ! -e "$primary" ] || die "refusing to overwrite existing $primary"
    [ ! -e "$backup" ] || die "refusing to overwrite existing $backup"

    primary_tmp=$(/usr/bin/mktemp "$key_dir/.primary.XXXXXX")
    backup_tmp=$(/usr/bin/mktemp "$key_dir/.backup.XXXXXX")
    cleanup_key_temps()
    {
        /bin/rm -f "$primary_tmp" "$backup_tmp"
    }
    trap cleanup_key_temps EXIT
    trap 'exit 130' HUP INT TERM

    echo "Creating the PRIMARY release key." >&2
    read_new_passphrase PRIMARY
    "$OPENSSL" ecparam -name prime256v1 -genkey -noout |
        "$OPENSSL" ec -aes256 -passout fd:3 -out "$primary_tmp" 3<<<"$secret_passphrase"
    secret_passphrase=""
    echo "Creating the BACKUP release key. Use a different passphrase." >&2
    read_new_passphrase BACKUP
    "$OPENSSL" ecparam -name prime256v1 -genkey -noout |
        "$OPENSSL" ec -aes256 -passout fd:3 -out "$backup_tmp" 3<<<"$secret_passphrase"
    secret_passphrase=""

    /bin/chmod 600 "$primary_tmp" "$backup_tmp"
    /bin/mv "$primary_tmp" "$primary"
    /bin/mv "$backup_tmp" "$backup"
    trap - EXIT HUP INT TERM

    echo >&2
    echo "The script will ask once more for each passphrase so its public half can be printed." >&2
    primary_public=$(public_hex "$primary")
    backup_public=$(public_hex "$backup")

    cat <<EOF

Keys created (private files are encrypted and mode 600):
  PRIMARY: $primary
  BACKUP:  $backup

Put these two quoted public-key lines in src/update/UpdateKeys.h:
  "$primary_public",
  "$backup_public",

IMPORTANT: move $backup OFF this Mac after adding its public half to the
program. Keep it offline, for example on an encrypted USB stick or in a secure
password manager. Do not copy either private key into Git, GitHub Actions, or
the release repository. Use primary.pem for normal releases.
EOF
}

[ "$#" -ge 1 ] || { usage >&2; exit 2; }
command=$1
shift

pem=""
if [ "$command" = public ]; then
    [ "$#" -ge 1 ] || die "public needs the path to a PEM key"
    pem=$1
    shift
fi

while [ "$#" -gt 0 ]; do
    case "$1" in
        --dir)
            [ "$#" -ge 2 ] || die "--dir needs a directory"
            key_dir=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *) die "unknown argument: $1" ;;
    esac
done

case "$command" in
    create) create_keys ;;
    public) public_hex "$pem" ;;
    -h|--help) usage ;;
    *) usage >&2; die "unknown command: $command" ;;
esac
