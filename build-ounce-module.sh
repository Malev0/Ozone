#!/bin/bash
# Build one stratosphere module for the Ounce board against the staged libnx-ounce.
# Usage (devkitPro msys2 bash): build-ounce-module.sh <module> [debug|release] [variant...]
# The script works on the checkout it lives in.
#
# Variants:
#   research              define AMS_OUNCE_RESEARCH_PATCHES (debug builds only): loader keeps the
#                         no_aslr switch and the sdmc exefs IPS patches. Off by default; stock
#                         firmware has neither. Builds into the module's normal output directory.
#   any other word        boot_ounce only, e.g. "install_titles virtual_input": each defines
#                         AMS_OUNCE_BOOT_<NAME> and builds into build/<names>, out/<names>
#                         (pack with -Boot <names>).
#
# Use arguments and not the environment: `bash -l` drops the caller's environment.
# Optional environment, for callers that keep it:
#   LIBNX                 libnx-ounce library root (default: ../libnx-ounce-stage/opt/devkitpro/libounce
#                         next to this checkout)
#   OUNCE_JOBS            parallel make jobs (default 6)
#   OUNCE_EXTRA_SETTINGS  more -D flags appended to ATMOSPHERE_BUILD_SETTINGS
set -e
export DEVKITPRO=/opt/devkitpro
M=$1; CFG=${2:-debug}; shift; shift || true
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${LIBNX:=$HERE/../libnx-ounce-stage/opt/devkitpro/libounce}"
SETTINGS=""; EXTRA=(); NAMES=""
if [ "$CFG" = debug ]; then
  SETTINGS="-DAMS_BUILD_FOR_DEBUGGING"
  EXTRA+=(ATMOSPHERE_BUILD_FOR_DEBUGGING=1)
fi
for v in "$@"; do
  if [ "$v" = research ]; then
    if [ "$CFG" != debug ]; then echo "research patches need a debug build" >&2; exit 1; fi
    SETTINGS="$SETTINGS -DAMS_OUNCE_RESEARCH_PATCHES"
  else
    if [ "$M" != boot_ounce ]; then echo "variant '$v' is only for boot_ounce" >&2; exit 1; fi
    SETTINGS="$SETTINGS -DAMS_OUNCE_BOOT_$(echo "$v" | tr a-z A-Z)"
    NAMES="${NAMES:+${NAMES}_}$v"
  fi
done
if [ -n "$NAMES" ]; then EXTRA+=("ATMOSPHERE_BUILD_DIR=build/$NAMES" "ATMOSPHERE_OUT_DIR=out/$NAMES"); fi
SETTINGS="$SETTINGS $OUNCE_EXTRA_SETTINGS"
cd "$HERE/stratosphere/$M"
make -j"${OUNCE_JOBS:-6}" -f system_module.mk ATMOSPHERE_MAKEFILE_TARGET=ounce_$CFG ATMOSPHERE_BUILD_NAME=$CFG \
  ATMOSPHERE_BOARD=ounce-bee-001 ATMOSPHERE_CPU=arm-cortex-a78c "ATMOSPHERE_BUILD_SETTINGS=$SETTINGS" "${EXTRA[@]}" \
  LIBNX="$LIBNX"
