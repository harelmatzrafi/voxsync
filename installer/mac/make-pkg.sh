#!/bin/bash
# Makes dist/VoxSync-<version>-mac.pkg from the built VoxSync.vst3 (run after building the Sillage_VST3 target).
# Fails if the plugin isn't universal or has no ARA factory.
set -euo pipefail
cd "$(dirname "$0")/../.."

BUNDLE=$(find build -name VoxSync.vst3 -type d -path "*VST3*" | head -1)
[ -n "$BUNDLE" ] || { echo "VoxSync.vst3 not found"; exit 1; }
VERSION=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$BUNDLE/Contents/Info.plist")
echo "bundle: $BUNDLE  version: $VERSION"

BIN="$BUNDLE/Contents/MacOS/VoxSync"
lipo -archs "$BIN" | tee /dev/stderr | grep -q "x86_64" && lipo -archs "$BIN" | grep -q "arm64" \
  || { echo "not universal"; exit 1; }
grep -q '"ARA Main Factory Class"' "$BUNDLE/Contents/Resources/moduleinfo.json" \
  || { echo "no ARA factory in moduleinfo.json"; exit 1; }
echo "universal binary with ARA: ok"

# Apple Silicon only loads signed code: sign ad hoc (no Apple developer account)
codesign --force --deep --sign - "$BUNDLE"

STAGE=$(mktemp -d)
cp -R "$BUNDLE" "$STAGE/"
SCRIPTS=$(mktemp -d)
cat > "$SCRIPTS/preinstall" <<'EOF'
#!/bin/bash
# remove an older copy first, so nothing from it is left behind
rm -rf "/Library/Audio/Plug-Ins/VST3/VoxSync.vst3"
exit 0
EOF
cat > "$SCRIPTS/postinstall" <<'EOF'
#!/bin/bash
# downloaded installers mark files as quarantined; DAWs then refuse to load the plugin
xattr -dr com.apple.quarantine "/Library/Audio/Plug-Ins/VST3/VoxSync.vst3" 2>/dev/null || true
exit 0
EOF
chmod +x "$SCRIPTS/preinstall" "$SCRIPTS/postinstall"

mkdir -p dist
pkgbuild --root "$STAGE" --install-location /Library/Audio/Plug-Ins/VST3 \
  --identifier com.harelmatzrafi.voxsync.vst3 --version "$VERSION" --scripts "$SCRIPTS" \
  "dist/VoxSync-$VERSION-mac.pkg"
ls -la dist
