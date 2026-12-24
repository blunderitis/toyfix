#!/bin/bash
# Run after the clang preset build with static SDL3 and ANGLE from vcpkg.
set -euo pipefail
version=$(sed -n 's/^project(ToyFix VERSION \([0-9.]*\) LANGUAGES.*/\1/p' CMakeLists.txt)
name="ToyFix-$version-macos-$(uname -m)"
mkdir -p build/tmp build/release
work=$(mktemp -d "$PWD/build/tmp/mac.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
app="$work/ToyFix.app"
contents="$app/Contents"
resources="$contents/Resources"
frameworks="$contents/Frameworks"
exe="$contents/MacOS/toyfix"
mkdir -p "$contents/MacOS" "$frameworks" "$resources"/{examples/looks,examples/textures,blender,licenses}
cp build/clang/toyfix "$exe"
cp -R build/clang/{templates,materials,fonts,textures} "$resources/"
cp LICENSE THIRD_PARTY_NOTICES.md README.md render_video.py toyfix_mcp.py "$resources/"
cp blender/{import_character,export_toyfix}.py "$resources/blender/"
cp examples/tracking-shot.toyfix* examples/startup-chair.toyfix* examples/crt-{signal,test-card}.shader "$resources/examples/"
cp examples/looks/tv-noise.shader "$resources/examples/looks/"
cp examples/textures/{peeling-paint,zombie-diffuse}.ppm "$resources/examples/textures/"
for dep in angle zlib opengl-registry egl-registry; do
    cp "$ANGLE_ROOT/share/$dep/copyright" "$resources/licenses/$dep.txt"
done
cp "$ANGLE_ROOT"/lib/{liblibGLESv2_angle,liblibEGL_angle}.dylib "$frameworks/"
for lib in "$ANGLE_ROOT"/lib/libz.*.dylib; do
    if [[ -f "$lib" && ! -L "$lib" ]]; then cp "$lib" "$frameworks/"; fi
done

# Convert the project artwork to the required Finder icon sizes.
icons="$work/ToyFix.iconset"
mkdir "$icons"
for points in 16 32 128 256 512; do
    sips -s format png -z "$points" "$points" artwork/ToyFix.png --out "$icons/icon_${points}x${points}.png" >/dev/null
    pixels=$((points * 2))
    sips -s format png -z "$pixels" "$pixels" artwork/ToyFix.png --out "$icons/icon_${points}x${points}@2x.png" >/dev/null
done
iconutil --convert icns -o "$resources/ToyFix.icns" "$icons"
cat >"$contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleName</key><string>ToyFix</string>
  <key>CFBundleDisplayName</key><string>ToyFix</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleIdentifier</key><string>org.toyfix.ToyFix</string>
  <key>CFBundleExecutable</key><string>toyfix</string>
  <key>CFBundleIconFile</key><string>ToyFix.icns</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSMinimumSystemVersion</key><string>$MACOSX_DEPLOYMENT_TARGET</string>
  <key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST
plutil -lint "$contents/Info.plist"
for file in "$exe" "$frameworks"/*.dylib; do
    lipo "$file" -verify_arch "$(uname -m)"
    otool -L "$file"
    if otool -L "$file" | grep -Eq '^[[:space:]]+/(opt|Users|usr/local|private)/'; then
        echo "Nonportable library dependency" >&2
        exit 1
    fi
done
for lib in "$frameworks"/*.dylib; do codesign --force --sign - "$lib"; done
codesign --force --sign - "$app"
codesign --verify --deep --strict --verbose=2 "$app"

# Run outside the build tree. No environment library search paths may be needed.
(
    cd "$work"
    unset DYLD_LIBRARY_PATH DYLD_FALLBACK_LIBRARY_PATH
    "$exe" --info "$resources/examples/tracking-shot.toyfix"
    python3 -B "$OLDPWD/packaging/macos_check.py" "$app"
)
codesign --verify --deep --strict "$app"
ditto -c -k --norsrc --keepParent "$app" "build/release/$name.zip"
