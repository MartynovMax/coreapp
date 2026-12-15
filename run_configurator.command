#!/bin/bash

export PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"

pause_on_error() {
    if [ -t 0 ]; then
        printf '\nPress Return to close this launcher. '
        read -r _
    fi
}

if ! cd -- "$(dirname -- "$0")"; then
    printf 'Could not open the CoreApp folder.\n' >&2
    pause_on_error
    exit 1
fi

if ! python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
    printf 'Install Python 3.8 or later and make python3 available on PATH.\n' >&2
    pause_on_error
    exit 1
fi

python3 workspace/configure_allocator.py "$@"
status=$?
if [ "$status" -ne 0 ]; then
    pause_on_error
fi
exit "$status"
