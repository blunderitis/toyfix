#!/bin/bash
# Keep a single set of resources and sign only after combining the Mach-O files.
set -euo pipefail
mkdir -p build/tmp
work=$(mktemp -d "$PWD/build/tmp/universal.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
for arch in arm64 x86_64; do
    mkdir "$work/$arch"
    tar -xf "build/release/$arch.tar" -C "$work/$arch"
done
app="$work/arm64/ToyFix.app"
other="$work/x86_64/ToyFix.app"
contents="$app/Contents"
version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$contents/Info.plist")
cmp "$contents/Info.plist" "$other/Contents/Info.plist"
for file in "$contents/MacOS/toyfix" "$contents/Frameworks/"*.dylib; do
    lipo -create "$file" "$other/${file#"$app/"}" -output "$file.fat"
    mv "$file.fat" "$file"
    lipo "$file" -verify_arch arm64 x86_64
    lipo -info "$file"
done
chmod +x "$contents/MacOS/toyfix"
for lib in "$contents/Frameworks/"*.dylib; do codesign --force --sign - "$lib"; done
codesign --force --sign - "$app"
codesign --verify --deep --strict --verbose=2 "$app"

zip="$PWD/build/release/ToyFix-$version-macos-universal.zip"
ditto -c -k --norsrc --keepParent "$app" "$zip"
# Test a fresh extraction outside the build tree with no library path overrides.
checker="$PWD/packaging/macos_check.py"
cd "$work"
unset DYLD_LIBRARY_PATH DYLD_FALLBACK_LIBRARY_PATH
ditto -x -k "$zip" .
codesign --verify --deep --strict ToyFix.app
for arch in arm64 x86_64; do
    /usr/bin/arch "-$arch" ToyFix.app/Contents/MacOS/toyfix --info ToyFix.app/Contents/Resources/examples/tracking-shot.toyfix
    python3 -B "$checker" "$PWD/ToyFix.app" "$arch"
done
codesign --verify --deep --strict ToyFix.app
