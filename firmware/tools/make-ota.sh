#!/usr/bin/env bash
#
# Package build/door_entry.bin as a Zigbee OTA file and emit the matching
# zigbee2mqtt index entry.
#
# Everything that has to agree between the firmware and the OTA file -- version,
# manufacturer code, image type -- is read back out of the headers rather than
# repeated here. A mismatch is silent and miserable to debug: the device simply
# never accepts the image, with no error anywhere.
#
# Usage:  firmware/tools/make-ota.sh [output-dir]
#
set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
fw_dir=$(dirname "$here")
out_dir=${1:-$fw_dir/build/ota}

bin=$fw_dir/build/door_entry.bin
builder=${ESP_ZIGBEE_SDK:-$HOME/esp/esp-zigbee-sdk}/tools/image_builder_tool/image_builder_tool.py

[ -f "$bin" ] || { echo "error: $bin not found -- run 'idf.py build' first" >&2; exit 1; }
[ -f "$builder" ] || { echo "error: image builder not found at $builder" >&2
                       echo "       set ESP_ZIGBEE_SDK to your esp-zigbee-sdk checkout" >&2; exit 1; }

# --- pull the values the firmware actually reports -------------------------

# Strip any trailing /* comment */ before taking the value, then drop the
# parentheses these defines are wrapped in.
grab() { grep -Po "^#define\s+$1\s+\K.*" "$2" | head -1 | sed 's:/\*.*::' | tr -d '()' | xargs; }

major=$(grab FW_VERSION_MAJOR "$fw_dir/main/door_entry.h")
minor=$(grab FW_VERSION_MINOR "$fw_dir/main/door_entry.h")
patch=$(grab FW_VERSION_PATCH "$fw_dir/main/door_entry.h")
ver_str=$(grab FW_VERSION_STR "$fw_dir/main/door_entry.h" | tr -d '"')
hw_ver=$(grab HW_VERSION_U8 "$fw_dir/main/door_entry.h")
manuf=$(grab OTA_MANUF_CODE "$fw_dir/main/ota.h")
image_type=$(grab OTA_IMAGE_TYPE "$fw_dir/main/ota.h")

# Must match FW_VERSION_U32 in door_entry.h exactly -- this is the number the
# device compares to decide an offered image is newer than what it is running.
file_version=$(( (major << 16) | (minor << 8) | patch ))

if [ "$ver_str" != "$major.$minor.$patch" ]; then
    echo "error: FW_VERSION_STR ($ver_str) disagrees with the version components" >&2
    echo "       ($major.$minor.$patch) -- fix main/door_entry.h" >&2
    exit 1
fi

mkdir -p "$out_dir"
ota_file=$out_dir/door-entry-$ver_str.ota

echo "Firmware   : $ver_str  (file version $file_version / $(printf '0x%08x' "$file_version"))"
echo "Manufacturer: $manuf   Image type: $image_type   HW version: $hw_ver"
echo "Input      : $bin ($(stat -c%s "$bin") bytes)"

# The tool names its own output (MANUF-TYPE-VERSION-ota-file.zigbee) and writes
# it into the current directory, so run it somewhere disposable and collect it.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

( cd "$work" && python3 "$builder" \
    -m "$manuf" \
    -i "$image_type" \
    -v "$file_version" \
    --min-hw-ver "$hw_ver" \
    --max-hw-ver "$hw_ver" \
    --tag 0 "$bin" )

produced=$(ls -t "$work"/*.zigbee 2>/dev/null | head -1)
[ -n "$produced" ] || { echo "error: image builder produced no .zigbee file" >&2; exit 1; }
mv "$produced" "$ota_file"

# --- zigbee2mqtt index -----------------------------------------------------
#
# z2m matches an offered image on modelId plus the manufacturer/image codes.
# Point z2m at this file with, in configuration.yaml:
#
#   ota:
#     zigbee_ota_override_index_location: /app/data/door-entry-ota-index.json
#
index=$out_dir/door-entry-ota-index.json
sha=$(sha512sum "$ota_file" | cut -d' ' -f1)

# JSON has no hex literals, and the headers define these in hex -- emit decimal
# or z2m fails to parse the index with a error that does not name the cause.
manuf_dec=$((manuf))
image_type_dec=$((image_type))

cat > "$index" <<EOF
[
  {
    "fileVersion": $file_version,
    "fileSize": $(stat -c%s "$ota_file"),
    "manufacturerCode": $manuf_dec,
    "imageType": $image_type_dec,
    "sha512": "$sha",
    "url": "door-entry-$ver_str.ota",
    "modelId": "door-entry"
  }
]
EOF

echo
echo "OTA file   : $ota_file ($(stat -c%s "$ota_file") bytes)"
echo "z2m index  : $index"
echo
echo "Deploy: copy both into the zigbee2mqtt data directory, set"
echo "  ota:"
echo "    zigbee_ota_override_index_location: /app/data/$(basename "$index")"
echo "in configuration.yaml, restart z2m, then use the device's OTA tab."
