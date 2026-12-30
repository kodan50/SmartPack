#!/bin/sh
# Compile SmartPack for this computer's CPU, and optionally install it.
set -eu

usage() {
    cat <<END
usage: ./compile.sh                 build into build/, then ask about installing
       ./compile.sh --install       build and install
       ./compile.sh --no-install    build only
       ./compile.sh --uninstall     remove an installed copy
       --prefix DIR                 install location (default: /usr/local)
       --deps                       install anything missing without asking
       --no-deps                    never install anything missing, only name it
END
}
die() { echo "error: $*" >&2; exit 1; }

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
prefix=/usr/local
action=ask
deps=ask
while [ $# -gt 0 ]; do
    case $1 in
        --install)    action=install ;;
        --no-install) action=build ;;
        --uninstall)  action=uninstall ;;
        --deps)       deps=yes ;;
        --no-deps)    deps=no ;;
        --prefix)     [ $# -ge 2 ] || die "--prefix needs a folder"; prefix=$2; shift ;;
        -h|--help)    usage; exit 0 ;;
        *)            usage >&2; exit 2 ;;
    esac
    shift
done
case $prefix in /*) ;; *) die "--prefix must be an absolute path" ;; esac
libdir=$prefix/lib/smartpack
link=$prefix/bin/smartpack
guilink=$prefix/bin/smartpack-gui

# use sudo only if the install location is not writable by this user
as_needed() {
    dir=$prefix
    while [ ! -e "$dir" ]; do dir=$(dirname -- "$dir"); done
    if [ -w "$dir" ] && { [ ! -d "$prefix/bin" ] || [ -w "$prefix/bin" ]; } &&
                        { [ ! -d "$prefix/lib" ] || [ -w "$prefix/lib" ]; }; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        die "no permission to write to $prefix (run as root, or choose --prefix)"
    fi
}

# never touch a command of the same name that this script did not create
ours() { [ -L "$link" ] && [ "$(readlink "$link")" = "$libdir/smartpack" ]; }
guiours() { [ -L "$guilink" ] && [ "$(readlink "$guilink")" = "$libdir/smartpack-gui" ]; }

if [ "$action" = uninstall ]; then
    if ! ours && [ ! -e "$libdir" ]; then echo "SmartPack is not installed in $prefix"; exit 0; fi
    if ours; then as_needed rm -f -- "$link"; fi
    if guiours; then as_needed rm -f -- "$guilink"; fi
    as_needed rm -f -- "$libdir/smartpack-gui" "$libdir/smartpack" "$libdir/smpk.py" "$libdir/recovery.py" "$libdir/tensorpack" "$libdir/ggufpack"
    as_needed rm -rf -- "$libdir/__pycache__"
    if [ -d "$libdir" ]; then as_needed rmdir -- "$libdir"; fi
    echo "Removed SmartPack from $prefix"
    venv=${XDG_DATA_HOME:-$HOME/.local/share}/smartpack/venv
    [ ! -d "$venv" ] || echo "PySide6 for the GUI is kept in $venv (delete that folder to remove it)"
    exit 0
fi

# ---------------------------------------------------------------- requirements
# Needed: a C++17 compiler, Python 3.8+ with lzma, xz, and PySide6 for the GUI.
# Whatever is missing is offered from the system's package manager. Where the system
# has no PySide6 package, it comes from PyPI into a private Python environment for
# this user ($venv), which the GUI looks for.
venv=${XDG_DATA_HOME:-$HOME/.local/share}/smartpack/venv

pm=
for m in apt-get dnf pacman zypper apk; do
    if command -v "$m" >/dev/null 2>&1; then pm=$m; break; fi
done
# pkg THING: this package manager's name for it (nothing if it has none)
pkg() {
    case $pm:$1 in
        apt-get:cxx|apk:cxx)            echo g++ ;;
        dnf:cxx|zypper:cxx)             echo gcc-c++ ;;
        pacman:cxx)                     echo gcc ;;
        pacman:python)                  echo python ;;
        *:python)                       echo python3 ;;
        apt-get:xz)                     echo xz-utils ;;
        *:xz)                           echo xz ;;
        apt-get:pyside)                 echo python3-pyside6.qtwidgets ;;
        dnf:pyside|zypper:pyside)       echo python3-pyside6 ;;
        pacman:pyside)                  echo pyside6 ;;
        apk:pyside)                     echo py3-pyside6 ;;
        apk:par2)                       echo par2cmdline ;;
        pacman:par2)                    echo par2cmdline ;;
        *:par2)                         echo par2 ;;
        apt-get:venv)                   echo python3-venv ;;
        apt-get:xcursor|zypper:xcursor) echo libxcb-cursor0 ;;
        *:xcursor)                      echo xcb-util-cursor ;;
    esac
}
# available PACKAGE: the package manager offers it
available() {
    case $pm in
        apt-get) apt-cache show "$1" 2>/dev/null | grep -q '^Package:' ;;
        dnf)     dnf -q info "$1" >/dev/null 2>&1 ;;
        pacman)  pacman -Si "$1" >/dev/null 2>&1 ;;
        zypper)  zypper -q info "$1" 2>/dev/null | grep -q '^Name' ;;
        apk)     apk search -e "$1" 2>/dev/null | grep -q . ;;
        *)       return 1 ;;
    esac
}

find_cxx() {
    cxx=${CXX:-}
    if [ -z "$cxx" ]; then
        for c in g++ clang++; do
            if command -v "$c" >/dev/null 2>&1; then cxx=$c; break; fi
        done
    fi
    [ -n "$cxx" ] && command -v "$cxx" >/dev/null 2>&1
}
have_python() { python3 -c 'import sys, lzma; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; }
# prints the Python that has PySide6: the system's, else the private one
gui_python() {
    for p in python3 "$venv/bin/python"; do
        if "$p" -c 'import PySide6.QtWidgets' >/dev/null 2>&1; then echo "$p"; return 0; fi
    done
    return 1
}
# PySide6 from PyPI brings Qt but not this library, which Qt needs to show windows on X11
have_xcursor() {
    { ldconfig -p 2>/dev/null || /sbin/ldconfig -p 2>/dev/null; } | grep -q 'libxcb-cursor\.so\.0'
}

check() {
    missing= pkgs= get_venv=
    add() { p=$(pkg "$1"); [ -z "$p" ] || pkgs="$pkgs $p"; }
    find_cxx || { missing="$missing, a C++ compiler"; add cxx; }
    command -v xz >/dev/null 2>&1 || { missing="$missing, xz"; add xz; }
    have_python || { missing="$missing, Python 3.8+"; add python; }
    command -v par2 >/dev/null 2>&1 || { missing="$missing, par2 (for recovery data)"; add par2; }
    if gp=$(gui_python); then
        [ "$gp" = python3 ] || have_xcursor || { missing="$missing, libxcb-cursor (for the GUI)"; add xcursor; }
    else
        missing="$missing, PySide6 (for the GUI)"
        if [ -n "$pm" ] && available "$(pkg pyside)"; then
            add pyside
        else
            get_venv=yes
            python3 -c 'import venv, ensurepip' >/dev/null 2>&1 || add venv
            have_xcursor || { missing="$missing, libxcb-cursor (for the GUI)"; add xcursor; }
        fi
    fi
    missing=${missing#, }
}

install_deps() {
    if [ -n "$pkgs" ]; then
        if [ "$(id -u)" = 0 ]; then sudo=
        elif command -v sudo >/dev/null 2>&1; then sudo=sudo
        else echo "Cannot install packages: not root and no sudo" >&2; return 1
        fi
        case $pm in
            apt-get) $sudo apt-get update && $sudo apt-get install -y $pkgs ;;
            dnf)     $sudo dnf install -y $pkgs ;;
            pacman)  $sudo pacman -S --needed --noconfirm $pkgs ;;
            zypper)  $sudo zypper --non-interactive install $pkgs ;;
            apk)     $sudo apk add $pkgs ;;
        esac || { echo "Installing packages failed" >&2; return 1; }
    fi
    if [ -n "$get_venv" ]; then
        if [ ! -x "$venv/bin/python" ] || ! "$venv/bin/python" -c '' >/dev/null 2>&1; then
            rm -rf -- "$venv"
            mkdir -p -- "$(dirname -- "$venv")"
            python3 -m venv -- "$venv" || { echo "Could not create $venv" >&2; return 1; }
        fi
        "$venv/bin/python" -m pip install --upgrade --disable-pip-version-check PySide6-Essentials ||
            { echo "Installing PySide6 from PyPI failed" >&2; return 1; }
    fi
}

check
if [ -n "$missing" ]; then
    echo "Missing: $missing"
    if [ -z "$pkgs$get_venv" ]; then
        echo "No package manager known to this script was found; please install them yourself." >&2
    else
        echo "To install them, this script would run:"
        case $pm in
            apt-get) [ -z "$pkgs" ] || echo "  sudo apt-get update && sudo apt-get install -y$pkgs" ;;
            dnf)     [ -z "$pkgs" ] || echo "  sudo dnf install -y$pkgs" ;;
            pacman)  [ -z "$pkgs" ] || echo "  sudo pacman -S --needed --noconfirm$pkgs" ;;
            zypper)  [ -z "$pkgs" ] || echo "  sudo zypper --non-interactive install$pkgs" ;;
            apk)     [ -z "$pkgs" ] || echo "  sudo apk add$pkgs" ;;
        esac
        [ -z "$get_venv" ] || echo "  PySide6 from PyPI (about 85 MB) into $venv"
        go=$deps
        if [ "$go" = ask ]; then
            go=no
            if [ -t 0 ]; then
                printf 'Install them now? [Y/n] '
                read -r answer || answer=n
                case $answer in ''|[yY]|[yY][eE][sS]) go=yes ;; esac
            fi
        fi
        if [ "$go" = yes ]; then
            install_deps || true
            check
            [ -z "$missing" ] || echo "Still missing: $missing" >&2
        fi
    fi
    case $missing in
        *compiler*|*xz*|*Python*) die "cannot build without a C++ compiler, xz and Python 3.8+" ;;
    esac
    [ -z "$missing" ] || echo "Building anyway; the GUI will not run until that is installed (re-run ./compile.sh)." >&2
fi

# ---------------------------------------------------------------- build
build=$here/build
mkdir -p "$build"
work=$(mktemp -d "$build/.work.XXXXXX")
trap 'rm -rf -- "${work:?}"' EXIT
trap 'exit 130' INT TERM

native=-march=native
echo 'int main(){}' | "$cxx" $native -x c++ - -o "$work/probe" >/dev/null 2>&1 || native=-mcpu=native
echo 'int main(){}' | "$cxx" $native -x c++ - -o "$work/probe" >/dev/null 2>&1 || native=

echo "Compiling with $cxx ${native:-(no CPU tuning available)}..."
# every module in formats/ and codecs/ is built in
"$cxx" -O3 $native -std=c++17 -pthread -I "$here/src" "$here/src/tensorpack.cpp" \
    "$here"/src/formats/*.cpp "$here"/src/codecs/*.cpp -o "$work/tensorpack" ||
    die "compilation failed (GCC 9 or newer, or a recent Clang, is expected)"
cp "$here/src/smartpack" "$here/src/smartpack-gui" "$here/src/smpk.py" "$here/src/recovery.py" "$work/"
chmod 755 "$work/smartpack" "$work/smartpack-gui" "$work/tensorpack"
chmod 644 "$work/smpk.py" "$work/recovery.py"

echo "Testing..."
python3 "$here/src/selftest.py" "$work" >"$work/log" 2>&1 || { cat "$work/log" >&2; die "self-test failed"; }

mv -f "$work/tensorpack" "$work/smartpack" "$work/smartpack-gui" "$work/smpk.py" "$work/recovery.py" "$build/"
rm -f -- "$build/ggufpack"                      # left over from earlier versions
echo "Built: $build/smartpack"

# ---------------------------------------------------------------- install
if [ "$action" = ask ]; then
    action=build
    if [ -t 0 ]; then
        printf 'Install system-wide into %s? [y/N] ' "$prefix"
        read -r answer || answer=
        case $answer in [yY]|[yY][eE][sS]) action=install ;; esac
    fi
fi
if [ "$action" = install ]; then
    if { [ -e "$link" ] || [ -L "$link" ]; } && ! ours; then
        die "$link already exists and is not from this installer; nothing was installed"
    fi
    if { [ -e "$guilink" ] || [ -L "$guilink" ]; } && ! guiours; then
        die "$guilink already exists and is not from this installer; nothing was installed"
    fi
    as_needed mkdir -p -- "$libdir" "$prefix/bin"
    as_needed cp -f -- "$build/smartpack" "$build/smartpack-gui" "$build/smpk.py" "$build/recovery.py" "$build/tensorpack" "$libdir/"
    as_needed chmod 755 "$libdir" "$libdir/smartpack" "$libdir/smartpack-gui" "$libdir/tensorpack"
    as_needed chmod 644 "$libdir/smpk.py" "$libdir/recovery.py"
    as_needed rm -f -- "$libdir/ggufpack"
    ours || as_needed ln -s -- "$libdir/smartpack" "$link"
    guiours || as_needed ln -s -- "$libdir/smartpack-gui" "$guilink"
    echo "Installed. Run: smartpack --help, or smartpack-gui    (remove with: ./compile.sh --uninstall)"
else
    echo "Not installed. Run it from there: $build/smartpack --help, or $build/smartpack-gui"
fi
