#!/bin/sh
# CI's package install: apt-get update and install, tried up to four times a minute apart.
#
#   tools/ci_apt_install.sh [apt-get install options] <package>...
#
# Ubuntu's mirrors are briefly inconsistent while they sync, and apt-get update then exits 100 on an index whose
# size or hash disagrees with the Release file ("Mirror sync in progress?", "Hash Sum mismatch"). On 2026-11-26 that
# failed one job in each of two runs, before any test ran. apt's own Acquire::Retries retries within seconds, which a
# sync outlasts, so the whole update is retried instead. sudo only where it is needed: a job that already runs as root
# may not have it.
set -u
SUDO=""
if [ "$(id -u)" != "0" ]; then SUDO="sudo"; fi

# A connection that sends nothing for 30 s is given up and retried, up to three times, by apt itself:
# a stalled download from the mirror once held one install for 34 minutes (2026-11-19).
APT_OPTS="-o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30 -o Acquire::Retries=3"
for attempt in 1 2 3 4; do
  # shellcheck disable=SC2086 # APT_OPTS is split into its words on purpose
  if $SUDO apt-get $APT_OPTS update && $SUDO apt-get $APT_OPTS install -y "$@"; then
    exit 0
  fi
  if [ "$attempt" -lt 4 ]; then
    echo "apt-get failed (attempt $attempt of 4), retrying in 60 s"
    sleep 60
  fi
done
echo "apt-get failed 4 times"
exit 1
