#!/bin/zsh
# Double-click this once on a Mac. It does what Setup.cmd does on Windows, and builds the app too.
cd "$(dirname "$0")" || exit 1
/bin/bash tools/setup_mac.sh "$@"
result=$?
echo
if [[ -t 0 ]]; then read -k 1 "?Press any key to close. "; echo; fi
exit $result
