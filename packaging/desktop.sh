#!/usr/bin/env bash
# Package a clean build/clang tree on a Linux or MSYS2 CLANG64 release runner.
set -euo pipefail
version=$(sed -n 's/^project(ToyFix VERSION \([0-9.]*\) LANGUAGES.*/\1/p' CMakeLists.txt)
platform=linux
exe=toyfix
if [[ ${MSYSTEM:-} == CLANG64 ]]; then platform=windows; exe=toyfix.exe; fi
name="ToyFix-$version-$platform-x86_64"
stage="$PWD/build/release/$name"
mkdir -p "$stage/examples" "$stage/blender"
cp blender/{import_character,export_toyfix}.py "$stage/blender/"
cp "build/clang/$exe" LICENSE THIRD_PARTY_NOTICES.md README.md render_video.py toyfix_mcp.py "$stage/"
cp -R build/clang/{templates,materials,fonts,textures} "$stage/"
cp examples/tracking-shot.toyfix* examples/startup-chair.toyfix* examples/crt-{signal,test-card}.shader "$stage/examples/"
mkdir -p "$stage/examples/looks" "$stage/examples/textures"
cp examples/looks/tv-noise.shader "$stage/examples/looks/"
cp examples/textures/{peeling-paint,zombie-diffuse}.ppm "$stage/examples/textures/"
if [[ $platform == windows ]]; then
    # EGL is loaded at runtime. Collect its dependencies as well as native imports.
    cp /clang64/bin/{libEGL,libGLESv2,SDL3}.dll "$stage/"
    mkdir -p "$stage/licenses"
    declare -A scanned
    queue=("$stage/$exe" "$stage"/*.dll)
    while (( ${#queue[@]} )); do
        file=${queue[0]}
        queue=("${queue[@]:1}")
        [[ -z ${scanned[$file]:-} ]] || continue
        scanned[$file]=1
        if [[ $file == *.dll ]]; then
            pkg=$(pacman -Qqo "/clang64/bin/$(basename "$file")")
            while IFS= read -r notice; do
                [[ -f $notice ]] || continue
                mkdir -p "$stage/licenses/$pkg"
                cp "$notice" "$stage/licenses/$pkg/"
            done < <(pacman -Qlq "$pkg" | grep '/share/licenses/' || true)
        fi
        while read -r dll; do
            if [[ -f /clang64/bin/$dll && ! -f $stage/$dll ]]; then
                cp "/clang64/bin/$dll" "$stage/"
                queue+=("$stage/$dll")
            fi
        done < <(llvm-objdump -p "$file" | sed -n 's/.*DLL Name: //p' | tr -d '\r')
    done
    (cd build/release && 7z a -tzip "$name.zip" "$name" >/dev/null)
else
    tar -C build/release -czf "build/release/$name.tar.gz" "$name"
fi
(cd "$stage" && "./$exe" --info examples/startup-chair.toyfix)
