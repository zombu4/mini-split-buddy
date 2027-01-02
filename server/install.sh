#!/usr/bin/env bash
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Installs the cloud gateway on a clean Ubuntu 26.04 server (design 10.1).
#
#   the released form:   curl -fsSL <this file of a server-v tag> | sudo bash -s -- --from "$SSH_CONNECTION"
#   from a local copy:   sudo bash install.sh --archive /path/msb-server-<version>.tar.gz [--sha256 <sum>] \
#                             --from "$SSH_CONNECTION"
#
# --from is your own SSH connection; your shell fills it in before sudo runs, which does not pass it on.
# --restore <backup archive> makes a new server from a backup.
# Every other word is the installer's own (setup/install) and is handed on; in the curl form it goes after
# `sudo bash -s --`:
#   --ports <broker>,<sign-up>   the dongle ports, where 8883 and 8884 are taken
#   --server-name <text>         what the web server calls itself in its replies
#   --origin-pull-ca <file>      the CA file of Cloudflare's Authenticated Origin Pulls
#   --spare '<line>'             the public line of a spare server key
#   --uninstall                  remove an install, finished or not
# Everything is inside main(), called on the last line, so a download that was cut off does nothing.

# Written by tools/pack_server.py before a release is tagged. Empty in the source tree on purpose.
MSB_VERSION="1.1.0-rc6"
MSB_SHA256="d8ab9c680456e7f5fbb82515d83ded9952fb736d535b01123c529009bd6b63b1"

main() {
    set -euo pipefail
    local archive="" sum="" work file
    local -a rest=()

    while [ $# -gt 0 ]; do
        case "$1" in
            --archive)
                [ $# -ge 2 ] || die "--archive needs a file"
                archive=$2
                shift 2
                ;;
            --sha256)
                [ $# -ge 2 ] || die "--sha256 needs a sum"
                sum=$2
                shift 2
                ;;
            *)
                rest+=("$1")
                shift
                ;;
        esac
    done

    [ "$(id -u)" = 0 ] || die "run this with sudo"
    command -v python3 >/dev/null || die "python3 is missing: this is not an Ubuntu 26.04 server"

    # Root's own folder (0700): what is checked is what is unpacked, nobody can swap the file in between.
    work=$(mktemp -d /tmp/msb-install.XXXXXXXX)
    # shellcheck disable=SC2064  # the folder's name is meant to be expanded now
    trap "rm -rf '$work'" EXIT

    if [ -z "$archive" ]; then
        if [ -z "$MSB_VERSION" ] || [ -z "$MSB_SHA256" ]; then
            die "run a released install.sh, or give --archive <file>"
        fi
        [ -z "$sum" ] || die "--sha256 goes with --archive"
        command -v curl >/dev/null || die "curl is missing: apt-get install curl"
        file="$work/msb-server-$MSB_VERSION.tar.gz"
        curl -fsSL --proto '=https' --proto-redir '=https' -o "$file" \
            "https://github.com/zombu4/mini-split-buddy/releases/download/server-v$MSB_VERSION/msb-server-$MSB_VERSION.tar.gz" \
            || die "the download failed"
        sum=$MSB_SHA256
    else
        [ -f "$archive" ] || die "no such file: $archive"
        file="$work/archive.tar.gz"
        cp -- "$archive" "$file"
        [ -n "$sum" ] || sum=$MSB_SHA256
    fi

    if [ -n "$sum" ]; then
        printf '%s  %s\n' "$sum" "$file" | sha256sum -c --status \
            || die "the SHA-256 of the archive is not $sum: nothing was unpacked"
    else
        echo "SHA-256 of the archive: $(sha256sum "$file" | cut -d ' ' -f 1) (none was given to compare it with)"
    fi

    mkdir "$work/package"
    tar -xzf "$file" --no-same-owner -C "$work/package" || die "the archive cannot be unpacked"
    [ -f "$work/package/setup/install" ] || die "this archive holds no installer"

    # The questions are read from /dev/tty, so standard input (the script itself, under curl) is not used.
    python3 -I "$work/package/setup/install" ${rest[@]+"${rest[@]}"} </dev/null
}

die() {
    echo "install.sh: $*" >&2
    exit 1
}

main "$@"
