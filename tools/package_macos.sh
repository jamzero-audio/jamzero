#!/usr/bin/env bash
# Packages a Release build into dist/JamZero-<version>-macos-<arch>.zip: JamZero.app and the CLAP, VST3 and AU plugins.
# Usage: tools/package_macos.sh [build-dir]   (default build/release, the universal preset; build/host works too)
# Signing and notarization run only when these are set (otherwise the bundles get a local, ad hoc signature):
#   MACOS_SIGN_IDENTITY   "Developer ID Application: ..." of a certificate in the keychain
#   NOTARY_APPLE_ID, NOTARY_TEAM_ID, NOTARY_PASSWORD   (app-specific password) for xcrun notarytool
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-$root/build/release}
version=$(sed -n 's/^project(jamzero VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
archs=$(lipo -archs "$build/apps/desktop/JamZero.app/Contents/MacOS/JamZero" 2>/dev/null || uname -m)
case "$archs" in *x86_64*arm64*|*arm64*x86_64*) arch=universal ;; *) arch=$archs ;; esac
name="JamZero-$version-macos-$arch"
stage="$root/dist/$name"

app="$build/apps/desktop/JamZero.app"
plugins="$build/plugins"
for b in "$app" "$plugins/JamZero.clap" "$plugins/JamZero.vst3" "$plugins/JamZero.component"; do
    [ -d "$b" ] || { echo "missing $b (build the host preset first)" >&2; exit 1; }
done

rm -rf "$stage" "$root/dist/$name.zip"
mkdir -p "$stage/Plugins"
cp -R "$app" "$stage/"
cp -R "$plugins/JamZero.clap" "$plugins/JamZero.vst3" "$plugins/JamZero.component" "$stage/Plugins/"

if [ -n "${MACOS_SIGN_IDENTITY:-}" ]; then
    echo "signing with $MACOS_SIGN_IDENTITY"
    sign() { codesign --force --timestamp --options runtime --sign "$MACOS_SIGN_IDENTITY" "$@"; }
    sign --entitlements "$root/apps/desktop/macos/JamZero.entitlements" "$stage/JamZero.app"
    for p in "$stage"/Plugins/*; do sign "$p"; done
else
    # No certificate: an ad hoc signature seals each bundle, macOS still blocks a downloaded one until its quarantine is removed
    for b in "$stage/JamZero.app" "$stage"/Plugins/*; do codesign --force --sign - "$b"; done
fi
for b in "$stage/JamZero.app" "$stage"/Plugins/*; do codesign --verify --strict "$b"; done

if [ -n "${MACOS_SIGN_IDENTITY:-}" ] && [ -n "${NOTARY_APPLE_ID:-}" ]; then
    echo "notarizing"
    (cd "$root/dist" && ditto -c -k --keepParent "$name" "$name-notarize.zip")
    xcrun notarytool submit "$root/dist/$name-notarize.zip" --apple-id "$NOTARY_APPLE_ID" --team-id "$NOTARY_TEAM_ID" \
        --password "$NOTARY_PASSWORD" --wait
    rm "$root/dist/$name-notarize.zip"
    for b in "$stage/JamZero.app" "$stage"/Plugins/*; do xcrun stapler staple "$b"; done
fi

signed="no"
[ -n "${MACOS_SIGN_IDENTITY:-}" ] && signed="yes"
cat > "$stage/INSTALL.txt" <<EOF
JamZero $version for macOS 12 or newer ($arch)

App: drag JamZero.app into Applications.
Plugins: copy them into your plugin folders, then restart your DAW:
  JamZero.clap       -> ~/Library/Audio/Plug-Ins/CLAP/
  JamZero.vst3       -> ~/Library/Audio/Plug-Ins/VST3/
  JamZero.component  -> ~/Library/Audio/Plug-Ins/Components/

Presets, models, impulses and tracks live in ~/Library/Application Support/JamZero (created on first use).
EOF
if [ "$signed" = "no" ]; then
    cat >> "$stage/INSTALL.txt" <<'EOF'

This build is not notarized by Apple: macOS blocks it the first time. After copying, run in Terminal the lines for what you installed:
  xattr -dr com.apple.quarantine /Applications/JamZero.app
  xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/CLAP/JamZero.clap
  xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/JamZero.vst3
  xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/JamZero.component
EOF
fi

(cd "$root/dist" && ditto -c -k --keepParent "$name" "$name.zip")
rm -rf "$stage"
echo "$root/dist/$name.zip (signed: $signed)"
