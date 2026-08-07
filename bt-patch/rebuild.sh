#!/usr/bin/env bash
# rebuild.sh -- patch or restore the ESP32 Bluetooth stack (libbt.a + esp_spp_api.h).
# Adds native SPP callbacks ESP_SPP_MODEM_STATUS_EVT (DTR->reset) and
# ESP_SPP_PORT_NEG_EVT (RPN->baud). See PATCH-NOTES.md.
#
#   ./rebuild.sh patch      install the patched pair (rebuilds it only if stale)
#   ./rebuild.sh restore    put the stock pair back
#   ./rebuild.sh status     show whether the live libs are patched or stock
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CORE="${CORE:-/home/brian/ESP/toolchains/esp32}"
LIBSROOT="$CORE/tools/esp32-arduino-libs"
LIBS="$LIBSROOT/esp32"
LIB="$LIBS/lib/libbt.a"
HDR="$LIBS/include/bt/host/bluedroid/api/include/api/esp_spp_api.h"
GCC="$CORE/tools/xtensa-esp-elf/bin/xtensa-esp32-elf-gcc"
AR="$CORE/tools/xtensa-esp-elf/bin/xtensa-esp32-elf-ar"
PATCH="$HERE/0001-spp-rfcomm-events.patch"
KEYFILE="$HERE/.snapshot.key"
FLASH_MODE_INC="$LIBS/qio_qspi/include"
IDF_SRC="${IDF_SRC:-/home/brian/ESP/toolchains/esp-idf}"
IDF_TAGFILE="$IDF_SRC/.ezlink-idf-tag"

die() { echo "error: $*" >&2; exit 1; }
is_patched() { grep -qE 'ESP_SPP_PORT_NEG_EVT|ESP_SPP_MODEM_STATUS_EVT' "$HDR" 2>/dev/null; }
idf_tag()    { awk '/^esp-idf:/{print $2}' "$LIBSROOT/versions.txt"; }
snapshot_key() { echo "$(idf_tag) $(sha256sum "$PATCH" | cut -c1-12)"; }  # sdk version + patch contents

install_pair() {   # $1 = orig|patched ; copies only if the live files differ
  if cmp -s "$LIB" "$HERE/libbt.a.$1" && cmp -s "$HDR" "$HERE/esp_spp_api.h.$1"; then
    echo ">> already $1; nothing to do"; return
  fi
  cp -f "$HERE/libbt.a.$1" "$LIB"; cp -f "$HERE/esp_spp_api.h.$1" "$HDR"
  echo ">> installed $1 pair"
}

sync_idf_src() {   # $1 = tag ; leave a clean stock components/bt at that tag; download only if needed
  local tag="$1" have=""
  [ -f "$IDF_TAGFILE" ] && have="$(cat "$IDF_TAGFILE")"
  if [ -d "$IDF_SRC/.git" ] && [ "$have" = "$tag" ]; then
    echo ">> esp-idf source cache is $tag (no download)"
  elif [ -d "$IDF_SRC/.git" ]; then
    echo ">> esp-idf source cache is '${have:-unknown}'; fetching $tag"
    git -C "$IDF_SRC" fetch --depth 1 origin "refs/tags/$tag:refs/tags/$tag"
    git -C "$IDF_SRC" checkout -f "tags/$tag"
    git -C "$IDF_SRC" sparse-checkout set components/bt
    echo "$tag" > "$IDF_TAGFILE"
  else
    echo ">> cloning esp-idf $tag (one time)"
    rm -rf "$IDF_SRC"
    git clone --depth 1 -b "$tag" --filter=blob:none --sparse https://github.com/espressif/esp-idf "$IDF_SRC"
    git -C "$IDF_SRC" sparse-checkout set components/bt
    echo "$tag" > "$IDF_TAGFILE"
  fi
  git -C "$IDF_SRC" checkout -- components/bt 2>/dev/null || true
  git -C "$IDF_SRC" clean -fdq components/bt 2>/dev/null || true
}

build_patched() {   # produce + install the patched pair for the current sdk
  local tag; tag="$(idf_tag)"; [ -n "$tag" ] || die "no esp-idf tag in $LIBSROOT/versions.txt"
  echo ">> building patched pair for esp-idf $tag"

  # stock base to patch: our saved orig if the live libs are already patched, else the live libs
  if is_patched; then
    [ -f "$HERE/libbt.a.orig" ] || die "live libs are patched but no orig snapshot; run get.py to reinstall stock"
    cp -f "$HERE/libbt.a.orig" "$LIB"; cp -f "$HERE/esp_spp_api.h.orig" "$HDR"
  else
    cp -f "$LIB" "$HERE/libbt.a.orig"; cp -f "$HDR" "$HERE/esp_spp_api.h.orig"
  fi

  sync_idf_src "$tag"
  local BT="$IDF_SRC/components/bt"
  echo ">> applying $(basename "$PATCH")"
  git -C "$IDF_SRC" apply --whitespace=nowarn "$PATCH"

  # include dirs are the ones components/bt/CMakeLists.txt compiles bt with
  local BTDIRS=(
    common/api/include/api common/btc/include common/btc/profile/esp/include
    common/btc/profile/esp/blufi/include common/hci_log/include common/ble_log/include
    common/osi/include common/include porting/include include/esp32/include
    host/bluedroid/api/include/api
    host/bluedroid/bta/include host/bluedroid/bta/ar/include host/bluedroid/bta/av/include
    host/bluedroid/bta/dm/include host/bluedroid/bta/gatt/include host/bluedroid/bta/hd/include
    host/bluedroid/bta/hf_ag/include host/bluedroid/bta/hf_client/include host/bluedroid/bta/hh/include
    host/bluedroid/bta/jv/include host/bluedroid/bta/pba/include host/bluedroid/bta/sdp/include
    host/bluedroid/bta/sys/include
    host/bluedroid/btc/include host/bluedroid/btc/profile/esp/include
    host/bluedroid/btc/profile/std/a2dp/include host/bluedroid/btc/profile/std/include
    host/bluedroid/common/include host/bluedroid/config/include host/bluedroid/device/include
    host/bluedroid/hci/include
    host/bluedroid/stack/a2dp/include host/bluedroid/stack/avct/include host/bluedroid/stack/avdt/include
    host/bluedroid/stack/avrc/include host/bluedroid/stack/btm/include host/bluedroid/stack/gap/include
    host/bluedroid/stack/gatt/include host/bluedroid/stack/goep/include host/bluedroid/stack/hid/include
    host/bluedroid/stack/include host/bluedroid/stack/l2cap/include host/bluedroid/stack/obex/include
    host/bluedroid/stack/rfcomm/include host/bluedroid/stack/sdp/include host/bluedroid/stack/smp/include
  )
  local BTINC=(); for d in "${BTDIRS[@]}"; do BTINC+=("-I$BT/$d"); done

  local OBJDIR; OBJDIR="$(mktemp -d)"; trap 'rm -rf "$OBJDIR"' EXIT
  local OBJECTS=( host/bluedroid/btc/profile/std/spp/btc_spp.c
                  host/bluedroid/bta/jv/bta_jv_act.c
                  host/bluedroid/stack/rfcomm/port_rfc.c
                  host/bluedroid/stack/rfcomm/port_api.c
                  host/bluedroid/stack/rfcomm/rfc_port_fsm.c )
  for rel in "${OBJECTS[@]}"; do
    echo ">> compiling $rel"
    "$GCC" @"$LIBS/flags/c_flags" @"$LIBS/flags/defines" \
           -iprefix "$LIBS/include/" @"$LIBS/flags/includes" \
           -I"$FLASH_MODE_INC" "${BTINC[@]}" \
           -c "$BT/$rel" -o "$OBJDIR/$(basename "$rel").obj"
    "$AR" r "$LIB" "$OBJDIR/$(basename "$rel").obj"
  done
  "$AR" s "$LIB"
  cp -f "$BT/host/bluedroid/api/include/api/esp_spp_api.h" "$HDR"

  cp -f "$LIB" "$HERE/libbt.a.patched"; cp -f "$HDR" "$HERE/esp_spp_api.h.patched"
  snapshot_key > "$KEYFILE"
  git -C "$IDF_SRC" checkout -- components/bt 2>/dev/null || true   # leave the cache stock
  echo ">> built + installed patched pair ($tag)"
}

case "${1:-status}" in
status)
  echo "sdk:  $(idf_tag)"
  is_patched && echo "live: patched" || echo "live: stock"
  ;;
restore)
  is_patched || { echo ">> already stock; nothing to do"; exit 0; }
  [ -f "$HERE/libbt.a.orig" ] || die "no orig snapshot; run get.py to reinstall stock"
  install_pair orig
  ;;
patch)
  if [ -f "$HERE/libbt.a.patched" ] && [ "$(cat "$KEYFILE" 2>/dev/null)" = "$(snapshot_key)" ]; then
    install_pair patched          # valid snapshot -> just make sure it's live
  else
    build_patched                 # stale/missing -> rebuild (syncs esp-idf only if needed)
  fi
  ;;
*) echo "usage: $0 {patch|restore|status}"; exit 2 ;;
esac
