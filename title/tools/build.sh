#!/usr/bin/env bash
# Reaper Range - builds the app folder dist/<titleId>/: compile, link, convert to the PS5 ELF layout, sign as a
# development FSELF, and add sce_sys and the libc runtime module.
# Copyright (C) 2026 BlackBearReloaded (ps5-native-app-boilerplate @ 470695e, tools/build.sh: the stages, flags and
# loader constants below); cut down to the app folder for ps5-lightgun.
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
for command in python3 sha256sum; do
    command -v "$command" >/dev/null || { echo "missing required command: $command" >&2; exit 2; }
done
bash "$root/tools/setup-native-dependencies.sh" >/dev/null

param="$root/sce_sys/param.json"
title_id=$(python3 -c '
import json, re, sys
v = json.load(open(sys.argv[1], encoding="utf-8"))
t = v.get("titleId", "")
if not re.fullmatch(r"PPSA\d{5}", t) or t not in v.get("contentId", ""):
    raise SystemExit("param.json: titleId must be PPSA + five digits and appear in contentId")
print(t)' "$param")

# Loader/container constants validated upstream on firmware 6.02 and 12.70 (separate from param.json's version).
module_sdk=0x02000009
companion_sdk=0x08050001
fself_magic=0x1D3D154F

bash "$root/tools/validate-assets.sh" "$root/sce_sys"

sdk_root="$root/.deps/native/ps5-payload-sdk"
zlib_root="$root/.deps/native/zlib/root"
zlib_archive=$(find "$zlib_root" -type f -name libz.a -print -quit)
cxx=${CXX:-$(command -v clang++-18 || command -v clang++ || true)}
[[ -n $cxx ]] || { echo "Clang++ was not found" >&2; exit 2; }

build="$root/build"
dist="$root/dist"
native="$root/tooling/native"
tool="$build/host/ps5-native-tool"
cc() { PS5_PAYLOAD_SDK="$sdk_root" sh "$root/tooling/prospero-clang18" "$@"; }
mkdir -p "$build/host" "$build/obj" "$dist"

# host tool: PIE -> PS5 ELF layout, FSELF signing and inspection
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -I "$zlib_root/usr/include" \
    "$native/native_app_builder.cpp" "$native/self_container.cpp" \
    "$native/elf_object.cpp" "$native/sce_module_writer.cpp" "$zlib_archive" -o "$tool"

# the title's sources, then the start-up code and C++ runtime glue
objects=()
while IFS= read -r -d '' source; do
    rel=${source#"$root/"}
    object="$build/obj/${rel//\//_}.o"
    if [[ $source == *.c ]]; then
        cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -c "$source" -o "$object"
    else
        cc -std=c++20 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti \
            -c "$source" -o "$object"
    fi
    objects+=("$object")
done < <(find "$root/src" -type f \( -name '*.c' -o -name '*.cpp' \) -print0 | sort -z)
(( ${#objects[@]} > 0 )) || { echo "src/ has no C or C++ sources" >&2; exit 2; }
for part in app_crt app_cpp_runtime; do
    cc -std=c++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
        -c "$native/$part.cpp" -o "$build/obj/$part.o"
done

"$sdk_root/bin/prospero-lld" -T "$native/ps5-pie.ld" --eh-frame-hdr \
    --version-script "$native/app-symbols.map" -e _start -o "$build/llvm-pie.elf" \
    "$build/obj/app_crt.o" "$build/obj/app_cpp_runtime.o" "${objects[@]}" \
    --as-needed "$sdk_root"/target/lib/*.so
"$tool" link --in "$build/llvm-pie.elf" --out "$build/eboot.elf" \
    --stub-dir "$sdk_root/target/lib" --module-sdk "$module_sdk" \
    --companion-sdk "$companion_sdk" --file-name eboot.elf

app="$dist/$title_id"
rm -rf -- "$app"
mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$build/eboot.elf" --out "$app/eboot.bin" --magic "$fself_magic"
cp "$param" "$app/sce_sys/param.json"
for asset in icon0.png pic0.dds pic1.dds; do
    [[ -f $root/sce_sys/$asset ]] && cp "$root/sce_sys/$asset" "$app/sce_sys/$asset"
done

# the clean-room libc module, generated and checked by tools/rebuild-libc.sh (already signed)
[[ -f $root/runtime/libc.prx ]] || bash "$root/tools/rebuild-libc.sh"
(cd "$root/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$root/runtime/libc.prx" "$app/sce_module/libc.prx"
"$tool" self --inspect --file "$app/sce_module/libc.prx"
"$tool" self --inspect --file "$app/eboot.bin"

printf 'Build complete.\nApp folder: %s\n' "$app"
