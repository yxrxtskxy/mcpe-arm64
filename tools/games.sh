# The games this project patches. Sourced by build_apk.sh and release.sh, which set ROOT and
# BUILD_TOOLS first.
#
# Each game becomes an app with a package of its own, so they install next to each other, each with
# its own private storage. Never change an APP_ID: Android would take the next build for a different app.
MINECRAFT_APK="$ROOT/game/minecraft-1.1.5.apk"
BREADIX_APK="$ROOT/game/BreadixClient_1.1.5.apk"

# identify_game <game APK>: tells the game by the APK's package name, whatever the file is called.
# Sets GAME_PACKAGE, GAME_TITLE, GAME_NAME (starts the names of the files built from it), APP_ID
# (the package of the app it becomes) and OUT (where build_apk.sh puts that app).
identify_game() {
    [ -f "$1" ] || { echo "missing game APK: $1" >&2; return 1; }
    GAME_PACKAGE=$("$BUILD_TOOLS/aapt2.exe" dump packagename "$(cygpath -m "$1")" | tr -d '\r')
    case "$GAME_PACKAGE" in
        com.mojang.minecraftpe)
            GAME_TITLE="Minecraft PE"
            GAME_NAME=MinecraftPE
            APP_ID=com.yxrxtskxy.mcpe.arm64 ;;
        com.mojang.minecraftbr)
            GAME_TITLE="Breadix Client"
            GAME_NAME=BreadixClient
            APP_ID=com.yxrxtskxy.breadix.arm64 ;;
        *)
            echo "$1 (package ${GAME_PACKAGE:-unknown}) is not one of the games in tools/games.sh" >&2
            return 1 ;;
    esac
    OUT="$ROOT/out/$GAME_NAME-1.1.5-arm64.apk"
}
