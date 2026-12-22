#!/bin/sh
# Installs Ubuntu packages on a CI runner.
#
#   scripts/install-packages.sh PACKAGE...
#
# A package server can be so slow that a download of some seconds takes half
# an hour. apt changes to the next server only when a server does not answer,
# not when it is slow. So the script gives the download a time limit. After a
# failure it tries again, without the first server in the mirror list of the
# runner. apt keeps the packages that it has. Only the download has the limit:
# a stop during the installation can leave a package half installed.
#
# Exit status: 0 on success, 2 on a usage error, and the status of the last
# command on another failure.
#
# Needs: sudo, apt-get, timeout.
set -eu

if [ $# -eq 0 ]; then
    echo "usage: $0 PACKAGE..." >&2
    exit 2
fi
attempts=3
seconds=120
# One server on each line, with the first choice at the top. The test of this
# script sets another file.
mirrors=${RAKIT_APT_MIRRORS:-/etc/apt/apt-mirrors.txt}

# The package server of Microsoft sometimes refuses a runner, and no package
# comes from it.
sudo rm -f /etc/apt/sources.list.d/microsoft-prod.*

attempt=1
while :; do
    status=0
    # shellcheck disable=SC2016 # The inner shell expands "$@".
    sudo timeout -k 10 "$seconds" sh -c \
        'apt-get update && apt-get install -y --download-only "$@"' sh "$@" || status=$?
    if [ "$status" -eq 0 ]; then
        break
    fi
    echo "install-packages: download $attempt of $attempts failed (exit status $status)" >&2
    if [ "$attempt" -eq "$attempts" ]; then
        exit "$status"
    fi
    attempt=$((attempt + 1))
    if [ -f "$mirrors" ] && [ "$(grep -c . "$mirrors")" -gt 1 ]; then
        echo "install-packages: do not use $(sed -n 1p "$mirrors")" >&2
        sudo sed -i 1d "$mirrors"
    fi
done
sudo apt-get install -y "$@"
