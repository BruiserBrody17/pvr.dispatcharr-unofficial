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
for attempt in 1 2 3 4; do
  if $SUDO apt-get update && $SUDO apt-get install -y "$@"; then
    exit 0
  fi
  if [ "$attempt" -lt 4 ]; then
    echo "apt-get failed (attempt $attempt of 4), retrying in 60 s"
    sleep 60
  fi
done
echo "apt-get failed 4 times"
exit 1
