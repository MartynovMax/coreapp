#!/bin/sh

if ! cd -- "$(dirname -- "$0")"; then
    printf 'Could not open the CoreApp folder.\n' >&2
    exit 1
fi

if ! python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
    printf 'Install Python 3.8 or later and make python3 available on PATH.\n' >&2
    exit 1
fi

exec python3 workspace/configure_allocator.py "$@"
