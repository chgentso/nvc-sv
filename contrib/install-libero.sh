#!/usr/bin/env bash
#
# Called by "nvc --install libero".
#

. "$(dirname "$BASH_SOURCE")/functions.sh"

LIBERO="${LIBERO:-$ACTEL_SW_DIR}"

if [ -n "$MSYSTEM" ] && [ -n "$LIBERO" ]; then
  LIBERO="$(cygpath -u "$LIBERO")"
fi

LIBERO="${LIBERO%/}"

if [ -z "$LIBERO" ]; then
  cat >&2 <<EOF

Set the LIBERO (or ACTEL_SW_DIR) environment variable to the Microchip/Microsemi
Libero installation directory.

EOF
  exit 1
fi

vtl_dir=""
for candidate in \
  "$LIBERO/Libero/lib/vtl/95" \
  "$LIBERO/Designer/lib/vtl/95" \
  "$LIBERO/lib/vtl/95" \
  "$LIBERO/vtl/95" \
  "$LIBERO/95" \
  "$LIBERO"; do
  if [ -d "$candidate" ] && compgen -G "$candidate/*.vhd" >/dev/null 2>&1; then
    vtl_dir="$candidate"
    break
  fi
done

actel_vhdl_dir=""
if [ -n "$vtl_dir" ]; then
  lib_root="$(dirname "$(dirname "$vtl_dir")")"
  if [ -d "$lib_root/actel/vhdl" ]; then
    actel_vhdl_dir="$lib_root/actel/vhdl"
  fi
else
  for candidate in \
    "$LIBERO/Libero/lib/actel/vhdl" \
    "$LIBERO/Designer/lib/actel/vhdl" \
    "$LIBERO/lib/actel/vhdl" \
    "$LIBERO/actel/vhdl" \
    "$LIBERO"; do
    if [ -d "$candidate" ] && compgen -G "$candidate/*/comps.vhd" >/dev/null 2>&1; then
      actel_vhdl_dir="$candidate"
      break
    fi
  done
fi

if [ -z "$vtl_dir" ] && [ -z "$actel_vhdl_dir" ]; then
  cat >&2 <<EOF
Could not find Libero VHDL simulation library sources in:
  $LIBERO/Libero/lib/vtl/95
  $LIBERO/Designer/lib/vtl/95

Ensure LIBERO points at a valid Libero installation directory.

EOF
  exit 1
fi

echo "Using Microchip Libero installation in $LIBERO"
echo

GLOBAL_OPTS="-M 128m"
A_OPTS="--relaxed"

ok_count=0
skipped=""

for STD in ${NVC_STD:-1993 2008}; do
  if [ -n "$vtl_dir" ]; then
    for f in "$vtl_dir"/*.vhd; do
      [ -f "$f" ] || continue
      lib="$(basename "$f" .vhd)"
      WORK="${lib}$(std_suffix $STD)"
      if ( analyse "$f" ); then
        ok_count=$((ok_count + 1))
      else
        skipped="$skipped $WORK"
        echo "Warning: skipped $f for VHDL-$STD" >&2
      fi
    done
  fi
  if [ -n "$actel_vhdl_dir" ]; then
    for d in "$actel_vhdl_dir"/*/; do
      [ -d "$d" ] || continue
      d="${d%/}"
      lib="$(basename "$d")"
      if [ -n "$vtl_dir" ] && [ -f "$vtl_dir/$lib.vhd" ]; then
        continue
      fi
      if [ -f "$d/comps.vhd" ]; then
        WORK="${lib}$(std_suffix $STD)"
        if ( analyse "$d/comps.vhd" ); then
          ok_count=$((ok_count + 1))
        else
          skipped="$skipped $WORK"
          echo "Warning: skipped $d/comps.vhd for VHDL-$STD" >&2
        fi
      fi
    done
  fi
done

if [ -n "$skipped" ]; then
  echo "Skipped libraries that failed to compile:$skipped"
fi

if [ "$ok_count" -eq 0 ]; then
  echo "Error: no Libero libraries compiled" >&2
  exit 1
fi
