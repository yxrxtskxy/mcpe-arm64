#!/bin/sh
# One command from a fresh checkout to a release of every game (Git Bash on Windows):
#   sh tools/release.sh [--install]
# Sets up whatever is missing, builds a release APK for each game and packs each in a folder of its
# own, with its checksum and a record of what went into it:
#   game/minecraft-1.1.5.apk        out/releases/<versionName>-arm64.<versionCode>/
#   game/BreadixClient_1.1.5.apk    out/releases/BreadixClient-<versionName>-arm64.<versionCode>/
# A game whose APK is not there is skipped. GAME_APK=<file> releases only that one.
# Finished setup steps are skipped, so re-running only rebuilds. --install then puts the releases
# on the connected phone with `adb install -r`, which keeps the worlds (ANDROID_SERIAL picks one of
# several phones).
#
# A new release needs a new versionCode, which the games share: bump it in
# android/app/build.gradle.kts. versionName is the game APK's own (1.1.5.1). Re-running with the
# same versionCode replaces those releases.
#
# Where each piece comes from (each is skipped once present):
#   Android SDK, NDK r29, JDK 17, Gradle   tools/setup_toolchain_windows.sh, checksum-verified
#   arm32 sysroot                          upstream tools/extract_sysroot.sh, in WSL (debugfs)
#   Boost headers                          WSL's libboost-dev, copied into .deps/boost-headers
#   signing key                            tools/make_signing_key.sh (~/.mcpe-arm64; back it up)
# Needs on PATH: git, curl, unzip, cmake, ninja, python3. WSL only while the sysroot or the Boost
# headers are missing.
#
# Uncommitted changes are built too, and BUILD-INFO.txt then says so. For quick test builds
# without a release folder, use tools/build_apk.sh.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ZB="$ROOT/upstream/ZettaBridge"
SDK=${ANDROID_SDK_ROOT:-$(cygpath -u "$LOCALAPPDATA")/Android/Sdk}
BUILD_TOOLS="$SDK/build-tools/35.0.0"
NDK_DIR="$SDK/ndk/29.0.14206865"
BOOST="$ROOT/.deps/boost-headers"
SIGNING="$HOME/.mcpe-arm64/signing.properties"
export JAVA_HOME=${MCPE_JAVA_HOME:-$(cygpath -m "$HOME/.jdks/temurin-17")}
WSL_DISTRO=${WSL_DISTRO:-Ubuntu-24.04}
. "$ROOT/tools/games.sh"

INSTALL=0
case "${1:-}" in
    "") ;;
    --install) INSTALL=1 ;;
    *) echo "usage: sh tools/release.sh [--install]" >&2; exit 2 ;;
esac

step() { printf '\n######## %s\n' "$*"; }
die() { printf 'release: %s\n' "$*" >&2; exit 1; }
# Runs a shell snippet in WSL; paths go in as Windows paths (cygpath -m) and wslpath converts them.
in_wsl() {
    command -v wsl.exe >/dev/null || die "WSL is needed for this step (with $WSL_DISTRO installed)"
    snippet=$1
    shift
    MSYS_NO_PATHCONV=1 wsl.exe -d "$WSL_DISTRO" --exec sh -c "$snippet" sh "$@"
}

# The upstream commit upstream/README.md names for ZettaBridge or Dynarmic.
upstream_commit() { sed -n "s/^$1  *\([0-9a-f]\{40\}\)  .*/\1/p" "$ROOT/upstream/README.md"; }

step "host tools and inputs"
for tool in git curl unzip sha256sum cmake ninja python3; do
    command -v "$tool" >/dev/null || die "$tool is not on PATH"
done
# From here on the script's arguments are the game APKs to release.
set --
SKIPPED=
if [ -n "${GAME_APK:-}" ]; then
    [ -f "$GAME_APK" ] || die "missing game APK: $GAME_APK"
    set -- "$GAME_APK"
else
    for game in "$MINECRAFT_APK" "$BREADIX_APK"; do
        if [ -f "$game" ]; then
            set -- "$@" "$game"
        else
            SKIPPED="$SKIPPED game/$(basename "$game")"
        fi
    done
    [ $# -gt 0 ] || die "no game APK: copy one or both of$SKIPPED into place"
fi
for game in "$@"; do echo "game APK: $game"; done
[ -z "$SKIPPED" ] || echo "not there, skipped:$SKIPPED"

step "sources"
# The files are built as they are. With uncommitted changes the commit alone does not rebuild the
# release, so BUILD-INFO.txt says so. Ignored files (build output, the sysroot, game/) do not count.
SOURCE="commit $(git -C "$ROOT" rev-parse HEAD) of this repository"
if [ -n "$(git -C "$ROOT" status --porcelain)" ]; then
    SOURCE="$SOURCE, plus uncommitted changes"
fi
ZETTA_COMMIT=$(upstream_commit ZettaBridge)
DYNARMIC_COMMIT=$(upstream_commit Dynarmic)
[ -n "$ZETTA_COMMIT" ] && [ -n "$DYNARMIC_COMMIT" ] || die "upstream/README.md does not name the upstream commits"
echo "$SOURCE"

step "toolchain"
sh "$ROOT/tools/setup_toolchain_windows.sh"

step "arm32 sysroot"
if [ -s "$ZB/sysroot/system/bin/linker" ] && [ -s "$ZB/sysroot/system/lib/libstdc++.so" ]; then
    echo "present"
else
    in_wsl 'command -v debugfs >/dev/null || {
            echo "WSL needs e2fsprogs: wsl -d $2 -u root apt-get install -y e2fsprogs curl unzip" >&2
            exit 1
        }
        cd "$(wslpath -u "$1")" && sh tools/extract_sysroot.sh' "$(cygpath -m "$ZB")" "$WSL_DISTRO"
fi

step "Boost headers"
if [ -f "$BOOST/boost/version.hpp" ]; then
    echo "present"
else
    in_wsl '[ -f /usr/include/boost/version.hpp ] || {
            echo "WSL needs libboost-dev: wsl -d $2 -u root apt-get install -y libboost-dev" >&2
            exit 1
        }
        dest=$(wslpath -u "$1")
        rm -rf "$dest.part" && mkdir -p "$dest.part"
        tar -C /usr/include -cf - boost | tar -C "$dest.part" -xf - && mv "$dest.part" "$dest"' \
        "$(cygpath -m "$BOOST")" "$WSL_DISTRO"
fi

step "signing key"
NEW_KEY=0
if [ -f "$SIGNING" ]; then
    echo "~/.mcpe-arm64 (existing)"
else
    sh "$ROOT/tools/make_signing_key.sh"
    NEW_KEY=1
fi

step "build"
BUILD_TYPE=release sh "$ROOT/tools/build_apk.sh" "$@"

NDK_VERSION=$(sed -n 's/^Pkg.Revision *= *//p' "$NDK_DIR/source.properties" | tr -d '\r')
BOOST_VERSION=$(sed -n 's/^#define BOOST_LIB_VERSION "\(.*\)"/\1/p' "$BOOST/boost/version.hpp")

# Packs the app built from a game APK as a release, and sets RELEASED to the released APK.
pack_release() {
    identify_game "$1"
    step "release: $GAME_TITLE"
    BADGING=$("$BUILD_TOOLS/aapt2.exe" dump badging "$(cygpath -m "$OUT")" | tr -d '\r')
    if printf '%s\n' "$BADGING" | grep -q '^application-debuggable'; then die "the built APK is debuggable"; fi
    PACKAGE_LINE=$(printf '%s\n' "$BADGING" | grep '^package:')
    PACKAGE=$(printf '%s\n' "$PACKAGE_LINE" | sed "s/.* name='\([^']*\)'.*/\1/")
    VERSION_CODE=$(printf '%s\n' "$PACKAGE_LINE" | sed "s/.* versionCode='\([^']*\)'.*/\1/")
    VERSION_NAME=$(printf '%s\n' "$PACKAGE_LINE" | sed "s/.* versionName='\([^']*\)'.*/\1/")
    # versionName is the game's, the same for every release, so the release is named by versionCode too.
    RELEASE="$VERSION_NAME-arm64.$VERSION_CODE"
    CERT=$("$BUILD_TOOLS/apksigner.bat" verify --print-certs "$(cygpath -m "$OUT")" 2>/dev/null | tr -d '\r' |
        sed -n 's/^Signer #1 certificate SHA-256 digest: //p')
    [ -n "$CERT" ] || die "apksigner could not verify $OUT"
    GAME_INFO=$(unzip -p "$OUT" assets/game/info.properties | tr -d '\r')

    NAME="$GAME_NAME-$RELEASE.apk"
    # Minecraft PE's release folders keep the name they had before there was a second game.
    case "$GAME_NAME" in
        MinecraftPE) DEST="$ROOT/out/releases/$RELEASE" ;;
        *) DEST="$ROOT/out/releases/$GAME_NAME-$RELEASE" ;;
    esac
    if [ -d "$DEST" ]; then
        echo "replacing $GAME_TITLE $RELEASE (for a new release, bump versionCode in android/app/build.gradle.kts)"
    fi
    rm -rf "$DEST"
    mkdir -p "$DEST"
    cp "$OUT" "$DEST/$NAME"
    (cd "$DEST" && sha256sum "$NAME" > SHA256SUMS)
    {
        echo "$GAME_TITLE 1.1.5 for arm64-only phones, release $RELEASE"
        echo
        echo "apk            $NAME"
        echo "sha256         $(cut -d' ' -f1 "$DEST/SHA256SUMS")"
        echo "package        $PACKAGE, versionCode $VERSION_CODE, versionName $VERSION_NAME"
        echo "signing cert   SHA-256 $CERT"
        echo "built          $(date -u '+%Y-%m-%d %H:%M UTC')"
        echo
        echo "game           $(printf '%s\n' "$GAME_INFO" | sed -n 's/^package=//p'), sha256 $(printf '%s\n' "$GAME_INFO" | sed -n 's/^sha256=//p')"
        echo "source         $SOURCE"
        echo "ZettaBridge    $ZETTA_COMMIT + this project's changes (upstream/)"
        echo "Dynarmic       $DYNARMIC_COMMIT + ZettaBridge's third_party/patches + this project's changes"
        echo "NDK            $NDK_VERSION"
        echo "Boost headers  $BOOST_VERSION"
        echo
        echo "Install: adb install -r $NAME"
        echo "It updates an earlier install signed with the same key and keeps its worlds."
        echo "Built from your own copy of the game: for your own devices, not for distribution."
    } > "$DEST/BUILD-INFO.txt"
    ls -la "$DEST"
    RELEASED="$DEST/$NAME"
}

# Replaces each game APK in the script's arguments by the APK released from it.
for game in "$@"; do
    pack_release "$game"
    shift
    set -- "$@" "$RELEASED"
done

if [ "$INSTALL" = 1 ]; then
    step "install"
    for apk in "$@"; do
        "$SDK/platform-tools/adb.exe" install -r "$(cygpath -m "$apk")"
    done
fi

step "done"
for apk in "$@"; do echo "release: $apk"; done
[ -z "$SKIPPED" ] || echo "not there, skipped:$SKIPPED"
if [ "$NEW_KEY" = 1 ]; then
    echo "A new signing key was created in ~/.mcpe-arm64. Back it up: updates only install over"
    echo "builds signed with the same key."
fi
