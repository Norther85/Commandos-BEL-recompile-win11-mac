#!/bin/bash
# build-mac.sh: Commandos: Behind Enemy Lines as a Mac app, built on this Mac
# from your own copy of the game. It checks what the Mac needs and says how to
# get anything missing, then recompiles the game's exe to C, builds that and
# makes the app.
#
#   ./build-mac.sh GAME   GAME is GOG's offline installer (the Windows one:
#                         setup_commandos_-_behind_enemy_lines_*.exe, with its
#                         -1.bin beside it), or a folder with comandos.exe in it
#   ./build-mac.sh        later runs: the game from last time
#
#   --check            check the Mac and the game; build nothing
#   --install          install what is missing with Homebrew, without asking
#   --language LANG    the language to unpack from GOG's installer: en-US (the
#                      default), de-DE, es-ES, fr-FR or it-IT
#   --relift           recompile the exe to C even if the C is up to date
#   --smoke            then a 66-second test run, with no window
#   -h, --help         this help
#
# Your game, the C made from it and the app stay on this Mac (git ignores
# them all). The app is for you, not for sharing.

set -u
set -o pipefail

ROOT=$(cd "$(dirname "$0")" && pwd) || exit 1
PROJ=$ROOT/commandos-recomp
GAME=$PROJ/game
VENV=$ROOT/pcrecomp/.venv
VPY=$VENV/bin/python
MACPORT=$ROOT/pcrecomp/tools/macport/macport.py
APP="$PROJ/build-mac/Commandos - Behind Enemy Lines.app"
DATA="$HOME/Library/Application Support/Commandos - Behind Enemy Lines"

# comandos.exe by its sha256: the release this is tested with, and the 1998 CDs.
GOG_SHA=349fab97a81f0e1403adaac410d38a08b0bb92f8399405715e6e0c640a2d0dd7
CD_SHAS='d4d0c4d62726e80a58607a169423bbb836c19e68b75052c6981824969f02c633
1c175899c022de70710c34bc6300f46097fb60145a96dca89593d2123a3a2b4a'

if [ -t 1 ]; then
  B=$'\033[1m' GRN=$'\033[32m' YEL=$'\033[33m' RED=$'\033[31m' N=$'\033[0m'
else
  B='' GRN='' YEL='' RED='' N=''
fi
step() { printf '\n%s%s%s\n' "$B" "$1" "$N"; }
ok()   { printf '  %sok%s    %s\n' "$GRN" "$N" "$1"; }
no()   { printf '  %sNO%s    %s\n' "$RED" "$N" "$1"; }
note() { printf '  %snote%s  %s\n' "$YEL" "$N" "$1"; }
# What you have to do, line by line; then the script stops.
todo() {
  printf '\n%sTo do:%s\n' "$B" "$N"
  for line in "$@"; do printf '  %s\n' "$line"; done
  printf '\nThen run %s again.\n' "$0"
  exit 1
}
fail() { printf '\n%s%s%s\n' "$RED" "$*" "$N" >&2; exit 1; }
ask() {
  [ -t 0 ] || return 1
  printf '%s [y/N] ' "$1"
  read -r answer || return 1
  case $answer in [yY]*) return 0 ;; esac
  return 1
}
have() { command -v "$1" >/dev/null 2>&1; }
lower() { printf '%s' "$1" | tr '[:upper:]' '[:lower:]'; }
# The file in folder $1 named $2, in any case.
find_in() {
  local f
  for f in "$1"/*; do
    if [ -e "$f" ] && [ "$(lower "$(basename "$f")")" = "$2" ]; then printf '%s\n' "$f"; return 0; fi
  done
  return 1
}
py_ok() { "$1" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; }
py_version() { "$1" -c 'import platform; print(platform.python_version())'; }
venv_ok() {
  [ -x "$VPY" ] && "$VPY" -c 'import sys, pefile, capstone
sys.exit(sys.version_info < (3, 10) or capstone.cs_version()[0] != 5)' 2>/dev/null
}

ARGS=("$@")
CHECK=0 INSTALL=0 RELIFT=0 SMOKE=0 GOG_LANG=en-US GIVEN=''
while [ $# -gt 0 ]; do
  case $1 in
    --check) CHECK=1 ;;
    --install) INSTALL=1 ;;
    --relift) RELIFT=1 ;;
    --smoke) SMOKE=1 ;;
    --language)
      [ $# -ge 2 ] || fail "--language needs a language: en-US, de-DE, es-ES, fr-FR or it-IT"
      GOG_LANG=$2; shift ;;
    --language=*) GOG_LANG=${1#*=} ;;
    -h|--help) sed -n '2,/^$/{s/^# \{0,1\}//;p;}' "$0"; exit 0 ;;
    -*) fail "$1: no such option (--help lists them)" ;;
    *) [ -z "$GIVEN" ] || fail "one game only (--help says what to give)"; GIVEN=$1 ;;
  esac
  shift
done
case $GOG_LANG in
  en-US|de-DE|es-ES|fr-FR|it-IT) ;;
  *) fail "--language $GOG_LANG: GOG's installer has en-US, de-DE, es-ES, fr-FR and it-IT" ;;
esac

# What was given: GOG's installer, or the game's folder (or its comandos.exe).
KIND=''
if [ -n "$GIVEN" ]; then
  [ -e "$GIVEN" ] || fail "$GIVEN: no such file or folder"
  GIVEN=$(cd "$(dirname "$GIVEN")" && pwd)/$(basename "$GIVEN")
  if [ -d "$GIVEN" ]; then
    KIND=folder
  else
    case $(lower "$(basename "$GIVEN")") in
      comandos.exe|comandos_w10.exe) KIND=folder GIVEN=$(dirname "$GIVEN") ;;
      *.exe) KIND=installer ;;
      *) fail "$GIVEN: give GOG's installer (setup_commandos_*.exe) or the folder with comandos.exe" ;;
    esac
  fi
fi

# ---------------------------------------------------------------- the Mac
step "This Mac"
[ "$(uname -s)" = Darwin ] || fail "This script is for macOS. On Windows, README.md has the steps."
if [ "$(sysctl -n sysctl.proc_translated 2>/dev/null)" = 1 ]; then
  no "this Terminal runs under Rosetta, as an Intel program"
  todo "Quit Terminal. In Finder, Applications, Utilities, choose Terminal, Get Info," \
       "and untick \"Open using Rosetta\"."
fi
if [ "$(uname -m)" = arm64 ]; then
  ok "macOS $(sw_vers -productVersion) on Apple silicon"
else
  note "macOS $(sw_vers -productVersion) on an Intel Mac: it should build, but it was tested only on Apple silicon"
fi
FREE=$(df -Pk "$ROOT" | awk 'NR == 2 {print int($4 / 1048576)}')
if [ "$FREE" -lt 2 ]; then
  no "free space: $FREE GB, where about 2 GB is needed (the game, the C, the build)"
  todo "Make room on this disk, or move this folder to a disk with more"
fi
ok "free space: $FREE GB (about 2 GB is needed)"

if xcode-select -p >/dev/null 2>&1 && xcrun --find clang >/dev/null 2>&1; then
  ok "Xcode command line tools: $(xcrun clang --version 2>/dev/null | head -1)"
else
  no "Xcode command line tools: the C compiler"
  todo "xcode-select --install" "(a window asks to install them; it takes a few minutes)"
fi

BREW=$(command -v brew 2>/dev/null)
ON_PATH=$BREW
if [ -z "$BREW" ]; then
  for b in /opt/homebrew/bin/brew /usr/local/bin/brew; do
    if [ -x "$b" ]; then BREW=$b; break; fi
  done
fi
if [ -z "$BREW" ]; then
  no "Homebrew: it installs the tools and libraries the build uses"
  todo "Install Homebrew, as https://brew.sh shows:" \
       '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"' \
       'and run the "Next steps" commands it prints at its end.'
fi
BREW_PREFIX=$("$BREW" --prefix)
if [ "$(uname -m)" = arm64 ] && [ "$BREW_PREFIX" != /opt/homebrew ]; then
  no "Homebrew in $BREW_PREFIX: that is the Intel one, and this Mac needs the Apple silicon one"
  todo "Install Homebrew again (https://brew.sh) in a Terminal that is not under Rosetta: it goes to /opt/homebrew"
fi
PATH=$BREW_PREFIX/bin:$BREW_PREFIX/sbin:$PATH
ok "Homebrew, in $BREW_PREFIX"
[ -n "$ON_PATH" ] || note "brew is not on your PATH: run the \"Next steps\" Homebrew printed when it installed"

# ---------------------------------------------------------------- tools and libraries
step "Tools and libraries"
MISSING=''
need_cmd() {   # the command, its Homebrew formula, what it is for
  if have "$1"; then ok "$1: $3"; else no "$1: $3"; MISSING="$MISSING $2"; fi
}
need_lib() {   # the pkg-config module, its Homebrew formula, what it is for
  if have pkg-config && pkg-config --exists "$1"; then
    ok "$1 $(pkg-config --modversion "$1"): $3"
  else
    no "$1: $3"; MISSING="$MISSING $2"
  fi
}
need_cmd cmake cmake "runs the build"
need_cmd ninja ninja "runs the build"
need_cmd pkg-config pkgconf "finds the libraries"
need_lib sdl2 sdl2 "the window, the sound, the mouse and the keys"
need_lib SDL2_ttf sdl2_ttf "text drawn with fonts"
need_lib libavformat ffmpeg "the movies"
if [ "$KIND" = installer ]; then need_cmd innoextract innoextract "unpacks GOG's installer"; fi

PY=''
if venv_ok; then
  ok "Python $(py_version "$VPY"), with pefile and capstone (pcrecomp/.venv): runs the recompiler"
elif [ -x "$VPY" ] && py_ok "$VPY"; then
  ok "Python $(py_version "$VPY") (pcrecomp/.venv): pefile and capstone go into it when building"
else
  for p in python3.13 python3.12 python3.14 python3.11 python3.10 python3; do
    c=$(command -v "$p" 2>/dev/null) || continue
    if py_ok "$c"; then PY=$c; break; fi
  done
  if [ -n "$PY" ]; then
    ok "Python $(py_version "$PY"): runs the recompiler (pcrecomp/.venv is made from it when building)"
  else
    no "Python 3.10 or newer: runs the recompiler"; MISSING="$MISSING python"
  fi
fi

if [ -n "$MISSING" ]; then
  echo
  if [ "$INSTALL" = 1 ] || { [ "$CHECK" = 0 ] && ask "Install them now with Homebrew (brew install$MISSING)?"; }; then
    # shellcheck disable=SC2086  # MISSING is a list of formulas
    "$BREW" install $MISSING || fail "brew install failed: see above"
    exec /bin/bash "$0" ${ARGS[@]+"${ARGS[@]}"}
  fi
  todo "brew install$MISSING"
fi

# ---------------------------------------------------------------- the game
step "Your game"
mkdir -p "$PROJ/work" || fail "cannot write in $PROJ"
MARK=$PROJ/work/game-unpacked-from        # which installer and language commandos-recomp/game came from
GAMEDIR=$GAME
if [ "$KIND" = installer ]; then
  if ! ls "${GIVEN%.*}"-1.bin >/dev/null 2>&1; then
    no "$(basename "${GIVEN%.*}")-1.bin is not beside the installer"
    todo "Download both files of GOG's offline installer (the .exe and the -1.bin) into one folder"
  fi
  ok "GOG's installer: $(basename "$GIVEN"), $GOG_LANG"
  if [ -e "$GAME" ] && [ ! -L "$GAME" ]; then
    if [ "$(cat "$MARK" 2>/dev/null)" = "$(basename "$GIVEN") $GOG_LANG" ]; then
      ok "unpacked before, into commandos-recomp/game"
      KIND=unpacked
    else
      no "commandos-recomp/game is there already: a game unpacked or copied there before"
      todo "Remove it (rm -rf commandos-recomp/game) to unpack this installer there," \
           "or run $0 with no GAME to build the game that is there"
    fi
  elif [ "$CHECK" = 1 ]; then
    note "it is unpacked into commandos-recomp/game when building, and comandos.exe checked then"
  else
    tmp=$PROJ/work/unpack
    rm -rf "$tmp" && mkdir -p "$tmp" || fail "cannot make $tmp"
    echo "  unpacking"
    if ! innoextract --gog --language "$GOG_LANG" --silent -d "$tmp" "$GIVEN" > "$tmp.log" 2>&1; then
      tail -5 "$tmp.log"
      fail "innoextract could not unpack $(basename "$GIVEN") (its whole output: $tmp.log)"
    fi
    exe=$(find "$tmp" -maxdepth 3 -type f -iname comandos.exe | head -1)
    [ -n "$exe" ] || fail "the installer had no comandos.exe: is it GOG's Commandos: Behind Enemy Lines?"
    # innoextract puts the installer's own files beside the game's: its setup
    # pictures (tmp), uninstaller (commonappdata), redistributables (__redist)
    # and GOG Galaxy's files (app). The game uses none of them.
    for d in tmp commonappdata __redist app; do rm -rf "${exe%/*}/$d"; done
    rm -f "$GAME"                                  # a link to a folder given before
    mv "${exe%/*}" "$GAME" || fail "cannot move the game to $GAME"
    rm -rf "$tmp" "$tmp.log"
    printf '%s %s\n' "$(basename "$GIVEN")" "$GOG_LANG" > "$MARK"
    ok "unpacked into commandos-recomp/game"
    KIND=unpacked
  fi
elif [ "$KIND" = folder ]; then
  GAMEDIR=$GIVEN
  if ! find_in "$GAMEDIR" comandos.exe >/dev/null && [ -d "$GAMEDIR/app" ]; then GAMEDIR=$GAMEDIR/app; fi
  if [ -e "$GAME" ] && [ ! -L "$GAME" ]; then
    if [ "$(cd "$GAME" && pwd -P)" != "$(cd "$GAMEDIR" && pwd -P)" ]; then
      no "commandos-recomp/game is a folder already, not a link to one"
      todo "Remove it or move it away to build $GIVEN," \
           "or run $0 with no GAME to build the game that is there"
    fi
  elif [ "$CHECK" = 0 ]; then
    rm -f "$GAME" && ln -s "$GAMEDIR" "$GAME" || fail "cannot link $GAME to $GAMEDIR"
  fi
  ok "$GAMEDIR (commandos-recomp/game links to it)"
elif [ -L "$GAME" ] && [ ! -e "$GAME" ]; then
  no "commandos-recomp/game links to $(readlink "$GAME"), which is not there any more"
  todo "Run $0 with your game's folder or GOG's installer"
elif [ ! -e "$GAME" ]; then
  no "no game given yet"
  todo "Give this script your copy of the game, one of:" \
       "  $0 \"\$HOME/Downloads/setup_commandos_-_behind_enemy_lines_1.1_(23145).exe\"" \
       "      GOG's offline installer (the Windows one), with its -1.bin in the same folder" \
       "  $0 /path/to/Commandos" \
       "      the folder with comandos.exe, from a PC the game is installed on"
else
  ok "commandos-recomp/game$( [ -L "$GAME" ] && printf ' (a link to %s)' "$(readlink "$GAME")")"
fi

SHA=''
if [ "$KIND" != installer ]; then
  EXE=$(find_in "$GAMEDIR" comandos.exe) || {
    no "no comandos.exe in $GAMEDIR"
    todo "Give the folder the game is installed in: the one with comandos.exe and WARGAME.DIR"
  }
  find_in "$GAMEDIR" wargame.dir >/dev/null || {
    no "no WARGAME.DIR beside comandos.exe: that is the game's data"
    todo "Give the whole game folder: comandos.exe, WARGAME.DIR and the DATOS, VIDEO and OUTPUT folders"
  }
  SHA=$(shasum -a 256 "$EXE" | awk '{print $1}')
  if [ "$SHA" = "$GOG_SHA" ]; then
    ok "$(basename "$EXE"): the 2009 release, as GOG sells it (the tested one)"
  elif printf '%s\n' "$CD_SHAS" | grep -qx "$SHA"; then
    no "$(basename "$EXE"): a 1998 CD version. Saving does not work in it, and it wants its CD"
    todo "Build the 2009 release instead: GOG sells it, in all five languages." \
         "(pcrecomp/docs/MACOS.md has the steps for building a CD version by hand.)"
  else
    note "$(basename "$EXE") is not a version this was tested with (sha256 ${SHA:0:16}...):"
    note "it is built anyway, but may crash where it differs. GOG's release is the tested one."
  fi
fi

if [ "$CHECK" = 1 ]; then
  step "Ready"
  if [ -n "$GIVEN" ]; then echo "  To build the app: $0 \"$GIVEN\""; else echo "  To build the app: $0"; fi
  exit 0
fi

# ---------------------------------------------------------------- Python packages
if ! venv_ok; then
  step "Python packages, in pcrecomp/.venv"
  if [ -e "$VENV" ] && ! py_ok "$VPY"; then
    no "pcrecomp/.venv is there, but not with Python 3.10 or newer"
    todo "rm -rf pcrecomp/.venv"
  fi
  if [ ! -x "$VPY" ]; then "$PY" -m venv "$VENV" || fail "could not make pcrecomp/.venv with $PY"; fi
  "$VPY" -m pip install --disable-pip-version-check --quiet -r "$ROOT/pcrecomp/requirements.txt" ||
    fail "pip could not install pefile and capstone: see above"
  venv_ok || fail "pcrecomp/.venv still has no pefile, or no capstone 5"
  ok "pefile and capstone, in pcrecomp/.venv"
fi

# ---------------------------------------------------------------- the C
step "Recompiling comandos.exe to C"
STAMP=$PROJ/work/lift.stamp               # the exe and the recompiler the C was made with
lifter_sum() {
  {
    cat "$PROJ/run_lift.py" "$PROJ/extra-entries.json" "$PROJ"/tools/*.py
    find "$ROOT/pcrecomp/tools" -name '*.py' ! -path '*/macport/*' ! -path '*/__pycache__/*' |
      LC_ALL=C sort | while IFS= read -r f; do cat "$f"; done
  } | shasum -a 256 | awk '{print $1}'
}
WANT="$SHA $(lifter_sum)"
if [ "$RELIFT" = 0 ] && [ -d "$PROJ/src/recomp/gen/Comandos" ] && [ "$(cat "$STAMP" 2>/dev/null)" = "$WANT" ]; then
  ok "the C is up to date with this comandos.exe (--relift makes it again)"
else
  echo "  about two minutes"
  rm -f "$STAMP"
  t0=$SECONDS
  (cd "$PROJ" && "$VPY" -I tools/rebase.py && "$VPY" -I tools/catalog.py --force && "$VPY" -I run_lift.py) ||
    fail "recompiling failed: see above"
  printf '%s\n' "$WANT" > "$STAMP"
  ok "the C, in commandos-recomp/src/recomp/gen ($((SECONDS - t0)) s)"
fi

# ---------------------------------------------------------------- the build and the app
step "Building (about a minute the first time)"
"$VPY" -I "$MACPORT" build "$PROJ" || fail "the build failed: see above"

step "Making the app"
"$VPY" -I "$MACPORT" app "$PROJ" || fail "making the app failed: see above"

if [ "$SMOKE" = 1 ]; then
  step "A test run: 66 s, no window"
  "$VPY" -I "$MACPORT" smoke "$PROJ" || fail "the test run failed: see above"
fi

step "Done"
cat <<EOF
  The app:  commandos-recomp/build-mac/Commandos - Behind Enemy Lines.app
  Play:     open "$APP"
            or drag it to Applications first: the game is inside it.
            It uses Homebrew's SDL2 and ffmpeg, so keep those installed.
  Keys:     F11 full screen, F12 sharp or smooth scaling,
            Ctrl+Cmd lets go of the mouse
  Saves:    $DATA
EOF
