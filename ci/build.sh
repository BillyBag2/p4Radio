#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

if [[ $# -lt 1 || $# -gt 2 || ( $# -eq 2 && $2 != --inc ) ]]; then
    echo "Usage: $0 CONFIG_NAME [--inc]" >&2
    exit 2
fi

config=$1
build_dir="build/$config"
output="ci/output/$config"
if [[ ! $config =~ ^[a-zA-Z0-9_-]+$ ]] || ! python3 - "$config" <<'PY'
import json, sys
with open("CMakePresets.json") as f:
    presets = json.load(f)["configurePresets"]
sys.exit(not any(p["name"] == sys.argv[1] and not p.get("hidden") for p in presets))
PY
then
    echo "Unknown project configuration: $config" >&2
    exit 2
fi

actions=()
if [[ ${2:-} != --inc ]]; then
    actions+=(fullclean)
fi

echo "Building $config"
mkdir -p ci/output
stage=$(mktemp -d "ci/output/.$config.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT
mkdir "$stage/bin" "$stage/all_in_one"
# EIM can expose idf.py only as a function in the parent shell.
if ! command -v idf.py >/dev/null; then
    export PATH="${IDF_PATH:?Activate ESP-IDF 6.1 first}/tools:$PATH"
fi
# An IDE terminal can export the previous board's chip. Let the preset
# select it and point idf.py's pre-CMake check at the same board's sdkconfig.
unset IDF_TARGET
idf.py --preset "$config" -D "SDKCONFIG=$build_dir/sdkconfig" "${actions[@]}" build \
    merge-bin -o "$PWD/$stage/all_in_one/p4Radio.bin"

# Preserve the relative paths used by flash_args and flasher_args.json.
python3 - "$build_dir" "$stage/bin" <<'PY'
import json, shutil, sys
from pathlib import Path

src, dest = map(Path, sys.argv[1:])
with (src / "flasher_args.json").open() as f:
    images = json.load(f)["flash_files"].values()
for name in [*images, "flash_args", "flasher_args.json", "p4Radio.elf", "p4Radio.map"]:
    (dest / name).parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src / name, dest / name)
PY

rm -rf -- "$output"
mv "$stage" "$output"
echo "Artifacts written to $output"
