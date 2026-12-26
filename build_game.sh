#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# macOS and Linux counterpart of the Build tab in Launcher.exe:
#   ./build_game.sh /path/to/disc2.iso [--extractor /path/to/extract-xiso]
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PYTHON="python3"
VENV="${SCRIPT_DIR}/private/venv"
if [[ -f "${VENV}/bin/python3" ]]; then
    PYTHON="${VENV}/bin/python3"
fi
if ! "${PYTHON}" -c "import sys; sys.exit(sys.version_info < (3, 12))" 2>/dev/null; then
    echo "Python 3.12 or newer is required; see docs/building.md." >&2
    exit 1
fi
# Debian and Ubuntu refuse a global pip install, so the build keeps its own packages.
if [[ "${PYTHON}" == "python3" ]]; then
    if ! "${PYTHON}" -m venv "${VENV}"; then
        rm -rf "${VENV}"
        echo "Could not create ${VENV}. On Debian or Ubuntu: sudo apt install python3-venv" >&2
        exit 1
    fi
    PYTHON="${VENV}/bin/python3"
fi
# Check now rather than after the disc import; --lift-only builds nothing.
if [[ " $* " != *" --lift-only "* ]]; then
    missing=()
    for tool in cmake ninja git; do
        command -v "${tool}" >/dev/null || missing+=("${tool}")
    done
    if [[ -n "${CXX:-}" ]]; then
        if ! command -v "${CXX}" >/dev/null; then
            cxx_bin="$("${PYTHON}" -c 'import os, shlex; parts = shlex.split(os.environ["CXX"]); print(parts[0] if parts else "")' 2>/dev/null || true)"
            [[ -n "${cxx_bin}" ]] && command -v "${cxx_bin}" >/dev/null || missing+=("${CXX}")
        fi
    elif ! command -v c++ >/dev/null && ! command -v clang++ >/dev/null; then
        missing+=("c++")
    fi
    if (( ${#missing[@]} )); then
        echo "Missing build tools: ${missing[*]}. On Linux run ./install_deps.sh; on macOS see docs/building.md." >&2
        exit 1
    fi
fi
exec "${PYTHON}" "${SCRIPT_DIR}/tools/build_game.py" "$@"
