#!/bin/sh
set -eu

if [ "$#" -ne 0 ]; then
    echo "Use build.sh without arguments." >&2
    exit 2
fi

project_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_dir="$project_dir/build"

case "$(uname -s)" in
    Darwin|Linux)
        ;;
    *)
        echo "The cluster emulator supports macOS and Linux." >&2
        exit 1
        ;;
esac

for tool in cmake c++; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Required build tool is missing: $tool" >&2
        exit 1
    fi
done

build_python=
for candidate in python3 python3.14 python3.13 python3.12 python3.11 python3.10; do
    if command -v "$candidate" >/dev/null 2>&1 &&
        "$candidate" -c 'import sys, pip, venv; assert (3, 10) <= sys.version_info[:2] < (3, 15)' \
        >/dev/null 2>&1; then
        build_python=$(command -v "$candidate")
        break
    fi
done

if [ -z "$build_python" ]; then
    echo "Python 3.10-3.14 with pip and venv is required." >&2
    exit 1
fi

echo "Preparing the GUI environment..."
if [ ! -x "$project_dir/.venv/bin/python" ]; then
    "$build_python" -m venv "$project_dir/.venv"
fi
"$project_dir/.venv/bin/python" -m pip install --disable-pip-version-check -e "$project_dir"

echo "Configuring the cluster emulator..."
cmake -S "$project_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release \
    -DPython3_EXECUTABLE="$project_dir/.venv/bin/python"

build_jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
if [ "$build_jobs" -gt 8 ]; then
    build_jobs=8
fi

echo "Building the cluster emulator..."
cmake --build "$build_dir" --parallel "$build_jobs"
