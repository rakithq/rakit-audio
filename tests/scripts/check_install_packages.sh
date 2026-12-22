#!/bin/sh
# Tests scripts/install-packages.sh with fake tools, so that the test installs
# nothing and needs no network.
#
#   sh tests/scripts/check_install_packages.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
source_dir=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# The fake sudo writes each command to the log. It changes only the mirror
# list of the test. The first FAKE_SLOW downloads end as if the time limit
# stopped them.
mkdir "$work/bin"
cat >"$work/bin/sudo" <<'END'
#!/bin/sh
echo "$*" >>"$FAKE_LOG"
case $1 in
sed)
    sed 1d "$RAKIT_APT_MIRRORS" >"$RAKIT_APT_MIRRORS.new"
    mv "$RAKIT_APT_MIRRORS.new" "$RAKIT_APT_MIRRORS"
    ;;
timeout)
    if [ "$(grep -c '^timeout' "$FAKE_LOG")" -le "$FAKE_SLOW" ]; then
        exit 124
    fi
    ;;
esac
END
chmod +x "$work/bin/sudo"
PATH="$work/bin:$PATH"
export FAKE_LOG="$work/log" RAKIT_APT_MIRRORS="$work/mirrors"

# Runs the script with three servers in the mirror list, and checks the exit
# status, the number of downloads and installations, and the first server that
# is left.
#   expect NAME SLOW STATUS DOWNLOADS INSTALLATIONS SERVER
expect() {
    printf 'http://one/\tpriority:1\nhttps://two/\tpriority:2\nhttps://three/\tpriority:3\n' \
        >"$RAKIT_APT_MIRRORS"
    : >"$FAKE_LOG"
    FAKE_SLOW=$2 sh "$source_dir/scripts/install-packages.sh" clang-19 ninja-build \
        >"$work/output" 2>&1
    result="$? $(grep -c '^timeout.* clang-19 ninja-build$' "$FAKE_LOG")"
    result="$result $(grep -c '^apt-get install -y clang-19 ninja-build$' "$FAKE_LOG")"
    result="$result $(sed -n '1s/.*:\/\/\(.*\)\/.*/\1/p' "$RAKIT_APT_MIRRORS")"
    if [ "$result" != "$3 $4 $5 $6" ]; then
        echo "FAILED: $1: got \"$result\", expected \"$3 $4 $5 $6\"" >&2
        sed 's/^/    /' "$work/output" "$FAKE_LOG" >&2
        failures=$((failures + 1))
    fi
}

expect "a good server needs one download" 0 0 1 1 one
expect "a slow server is not used again" 1 0 2 1 two
expect "the third download can pass" 2 0 3 1 three
expect "three slow servers stop the script before the installation" 3 124 3 0 three

if sh "$source_dir/scripts/install-packages.sh" >/dev/null 2>&1; then
    echo "FAILED: no package is a usage error" >&2
    failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures cases failed" >&2
    exit 1
fi
echo "all cases passed"
