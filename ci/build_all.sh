#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

configs=$(python3 - <<'PY'
import json
with open("CMakePresets.json") as f:
    for preset in json.load(f)["configurePresets"]:
        if not preset.get("hidden"):
            print(preset["name"])
PY
)

# ESP-IDF manages a shared managed_components directory.
while IFS= read -r config; do
    ci/build.sh "$config" "$@"
done <<< "$configs"
