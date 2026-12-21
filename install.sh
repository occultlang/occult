#!/usr/bin/env bash
# Builds occultc and installs it with the standard library.
#
#   ./install.sh                  into /usr/local (asks for sudo if needed)
#   ./install.sh --user           into ~/.local
#   ./install.sh --prefix DIR     into DIR
#   ./install.sh --uninstall      removes it again (with the same --user/--prefix)
#
# occultc and std/ go to PREFIX/lib/occult, with PREFIX/bin/occultc linking
# there: occultc finds std/ beside its real path.
set -euo pipefail
script="$(realpath "$0")"
cd "$(dirname "$script")"

prefix=/usr/local
uninstall=0
while [ $# -gt 0 ]; do
    case "$1" in
        --user) prefix="$HOME/.local" ;;
        --prefix) prefix="${2:?--prefix needs a directory}"; shift ;;
        --uninstall) uninstall=1 ;;
        -h|--help) sed -n '2,10p' "$script" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1 (try --help)" >&2; exit 2 ;;
    esac
    shift
done
prefix="$(realpath -m "$prefix")"
lib="$prefix/lib/occult"
bin="$prefix/bin"

# sudo only when the prefix isn't writable
existing="$prefix"
while [ ! -e "$existing" ]; do existing="$(dirname "$existing")"; done
sudo=""
if [ ! -w "$existing" ] || { [ -e "$bin" ] && [ ! -w "$bin" ]; }; then
    if [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null; then
        sudo="sudo"
    else
        echo "error: can't write to $prefix; try --user" >&2
        exit 1
    fi
fi

if [ "$uninstall" -eq 1 ]; then
    if [ -L "$bin/occultc" ] && [ "$(readlink "$bin/occultc")" = "../lib/occult/occultc" ]; then
        $sudo rm -f "$bin/occultc"
    fi
    $sudo rm -rf "$lib"
    echo "Removed occultc from $prefix"
    exit 0
fi

if [ ! -f std/stdio.occ ]; then
    echo "error: std/ is empty; run: git submodule update --init" >&2
    exit 1
fi
command -v cmake >/dev/null || { echo "error: cmake is not installed" >&2; exit 1; }

echo "Building occultc (Release)..."
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build --parallel

echo "Installing into $prefix..."
$sudo mkdir -p "$lib" "$bin"
$sudo rm -rf "$lib/std"
$sudo install -m 755 build/occultc "$lib/occultc"
$sudo cp -R std "$lib/std"
$sudo rm -rf "$lib/std/.git"
$sudo ln -sfn ../lib/occult/occultc "$bin/occultc"

# a program outside the repository, to check the stdlib is found
check="$(mktemp -d)"
trap 'rm -rf "$check"' EXIT
printf 'import stdio from std;\nfn main() i64 {\n    std::printf("ok\\n");\n    return 0;\n}\n' > "$check/check.occ"
if [ "$("$bin/occultc" "$check/check.occ" 2>&1)" != "ok" ]; then
    echo "error: the installed occultc did not run a test program" >&2
    exit 1
fi

echo "Installed occultc to $bin/occultc"
case ":$PATH:" in
    *":$bin:"*) ;;
    *) echo "Note: $bin is not on your PATH. Add this to your shell's startup file:"
       echo "    export PATH=\"$bin:\$PATH\"" ;;
esac
