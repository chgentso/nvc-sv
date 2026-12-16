#!/usr/bin/env bash
#
# Called by "nvc --install osvvm".
#

. "$(dirname "$BASH_SOURCE")/functions.sh"

if ! command -v git &>/dev/null; then
  echo "Error: missing git command, it is needed to download OSVVM"
  if [ -f /etc/debian_version ]; then
    echo " ==> try 'apt-get install git'"
  fi
  exit 1
fi

if ! command -v tclsh &>/dev/null; then
  echo "Error: missing tclsh command from TCL package"
  if [ -f /etc/debian_version ]; then
    echo " ==> try 'apt-get install tcl'"
  fi
  exit 1
fi

# A binary package ships the Tcllib packages needed by the OSVVM scripts
_tcllib="$(cd "$SCRIPT_DIR/../../share/nvc-sv/tcllib" 2>/dev/null && pwd)"
if [ -n "$_tcllib" ]; then
  export TCLLIBPATH="{$_tcllib}${TCLLIBPATH:+ $TCLLIBPATH}"
fi

git_wrapper https://github.com/osvvm/OsvvmLibraries 2025.06a

[ -d "$NVC_INSTALL_DEST" ] || mkdir -p "$NVC_INSTALL_DEST"

tclsh "$SCRIPT_DIR/install-osvvm.tcl"
