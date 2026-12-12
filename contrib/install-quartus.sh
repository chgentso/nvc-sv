#!/usr/bin/env bash
#
# Called by "nvc --install quartus".
#

. "$(dirname "$BASH_SOURCE")/functions.sh"

if [ -n "$MSYSTEM" ]; then
  QUARTUS_ROOTDIR="$(cygpath -u "$QUARTUS_ROOTDIR")"
fi

if [ -z "$QUARTUS_ROOTDIR" ]; then
  cat >&2 <<EOF

Set the QUARTUS_ROOTDIR environment variable to the Quartus installation
directory.  For example:

  export QUARTUS_ROOTDIR="/opt/quartus18/quartus"

EOF
  exit 1
fi

GLOBAL_OPTS="-M 128m"
A_OPTS="--relaxed --relative=$QUARTUS_ROOTDIR"

if [ -d "$QUARTUS_ROOTDIR/eda/sim_lib" ]; then
  src="$QUARTUS_ROOTDIR/eda/sim_lib"

  echo "Using Quartus installation in $QUARTUS_ROOTDIR"
  echo

  #
  # Old Quartus directory layout
  #

  for STD in ${NVC_STD:-1993 2008}; do

    analyse_list altera$(std_suffix $STD) <<EOF
$src/altera_primitives_components.vhd
$src/altera_primitives.vhd
EOF

    analyse_list altera_mf$(std_suffix $STD) <<EOF
$src/altera_mf_components.vhd
$src/altera_mf.vhd
EOF

    analyse_list lpm$(std_suffix $STD) <<EOF
$src/220pack.vhd
$src/220model.vhd
EOF

    if [ -f "$src/altera_lnsim_components.vhd" ]; then
      analyse_list altera_lnsim$(std_suffix $STD) <<EOF
$src/altera_lnsim_components.vhd
EOF
    fi

    analyse_list sgate$(std_suffix $STD) <<EOF
$src/sgate_pack.vhd
$src/sgate.vhd
EOF

    if [ -f "$src/max_atoms.vhd" ]; then
    analyse_list max$(std_suffix $STD) <<EOF
$src/max_atoms.vhd
$src/max_components.vhd
EOF
    fi

    if [ -f "$src/maxii_atoms.vhd" ]; then
    analyse_list maxii$(std_suffix $STD) <<EOF
$src/maxii_atoms.vhd
$src/maxii_components.vhd
EOF
    fi

    if [ -f "$src/maxv_atoms.vhd" ]; then
      analyse_list maxv$(std_suffix $STD) <<EOF
$src/maxv_atoms.vhd
$src/maxv_components.vhd
EOF
    fi

    if [ -f "$src/fiftyfivenm_atoms.vhd" ]; then
      analyse_list fiftyfivenm$(std_suffix $STD) <<EOF
$src/fiftyfivenm_atoms.vhd
$src/fiftyfivenm_components.vhd
EOF
    fi

    if [ -f "$src/fourteennm_atoms.vhd" ]; then
    analyse_list fourteennm$(std_suffix $STD) <<EOF
$src/fourteennm_atoms.vhd
$src/fourteennm_components.vhd
EOF
    fi

    if [ -f "$src/tennm_atoms.vhd" ]; then
    analyse_list tennm$(std_suffix $STD) <<EOF
$src/tennm_atoms.vhd
$src/tennm_components.vhd
EOF
    fi

    if [ -f "$src/cycloneiv_atoms.vhd" ]; then
    analyse_list cycloneiv$(std_suffix $STD) <<EOF
$src/cycloneiv_atoms.vhd
$src/cycloneiv_components.vhd
$src/cycloneiv_hssi_components.vhd
$src/cycloneiv_hssi_atoms.vhd
EOF
    fi

    if [ -f "$src/cycloneive_atoms.vhd" ]; then
      analyse_list cycloneive$(std_suffix $STD) <<EOF
$src/cycloneive_atoms.vhd
$src/cycloneive_components.vhd
EOF
    fi

    if [ -f "$src/cyclonev_atoms.vhd" ]; then
      analyse_list cyclonev$(std_suffix $STD) <<EOF
$src/cyclonev_atoms.vhd
$src/cyclonev_components.vhd
EOF
      # Older releases have no VHDL model of the transceivers
      if [ -f "$src/cyclonev_hssi_components.vhd" ]; then
        analyse_list cyclonev$(std_suffix $STD) <<EOF
$src/cyclonev_hssi_components.vhd
$src/cyclonev_hssi_atoms.vhd
EOF
      fi
    fi

    if [ -f "$src/cyclone10lp_atoms.vhd" ]; then
      analyse_list cyclone10lp$(std_suffix $STD) <<EOF
$src/cyclone10lp_atoms.vhd
$src/cyclone10lp_components.vhd
EOF
    fi

    if [ -f "$src/arriaii_atoms.vhd" ]; then
    analyse_list arriaii$(std_suffix $STD) <<EOF
$src/arriaii_atoms.vhd
$src/arriaii_components.vhd
$src/arriaii_hssi_components.vhd
$src/arriaii_hssi_atoms.vhd
EOF
    fi

    if [ -f "$src/stratixgx_atoms.vhd" ]; then
      analyse_list stratixgx$(std_suffix $STD) <<EOF
$src/stratixgx_atoms.vhd
$src/stratixgx_components.vhd
EOF
    fi

    # The HSSI package and entities belong to their own library
    if [ -f "$src/stratixgx_hssi_atoms.vhd" ]; then
      analyse_list stratixgx_gxb$(std_suffix $STD) <<EOF
$src/stratixgx_hssi_atoms.vhd
$src/stratixgx_hssi_components.vhd
EOF
    fi

    # The PCIe hard IP libraries use a string literal as the operand of
    # "sll" passed to the overloaded To_StdLogicVector which is ambiguous
    # in VHDL-2008 (BIT_VECTOR or STD_ULOGIC_VECTOR) so are VHDL-93 only
    if [ "$STD" = 1993 ]; then
      for fam in cycloneiv arriaii arriaiigz hardcopyiv stratixiv stratixv \
                 arriavgz; do
        if [ -f "$src/${fam}_pcie_hip_atoms.vhd" ]; then
          analyse_list ${fam}_pcie_hip$(std_suffix $STD) <<EOF
$src/${fam}_pcie_hip_components.vhd
$src/${fam}_pcie_hip_atoms.vhd
EOF
        fi
      done
    fi
  done

elif [ -d "$QUARTUS_ROOTDIR/questa_fse/intel/vhdl/src/altera" ]; then
  src="$QUARTUS_ROOTDIR/questa_fse/intel/vhdl/src/"

  echo "Using Quartus installation in $QUARTUS_ROOTDIR"
  echo

  #
  # Quartus 22.1 and later
  #

  for STD in ${NVC_STD:-1993 2008}; do

    analyse_list altera$(std_suffix $STD) <<EOF
$src/altera/altera_primitives_components.vhd
$src/altera/altera_primitives.vhd
EOF

    analyse_list altera_mf$(std_suffix $STD) <<EOF
$src/altera_mf/altera_mf_components.vhd
$src/altera_mf/altera_mf.vhd
EOF

    analyse_list lpm$(std_suffix $STD) <<EOF
$src/220model/220pack.vhd
$src/220model/220model.vhd
EOF

    analyse_list altera_lnsim$(std_suffix $STD) <<EOF
$src/altera_lnsim/altera_lnsim_components.vhd
EOF

    analyse_list sgate$(std_suffix $STD) <<EOF
$src/sgate/sgate_pack.vhd
$src/sgate/sgate.vhd
EOF

    if [ -d "$src/maxii" ]; then
      analyse_list maxii$(std_suffix $STD) <<EOF
$src/maxii/maxii_atoms.vhd
$src/maxii/maxii_components.vhd
EOF
    fi

    if [ -d "$src/maxv" ]; then
      analyse_list maxv$(std_suffix $STD) <<EOF
$src/maxv/maxv_atoms.vhd
$src/maxv/maxv_components.vhd
EOF
    fi

    if [ -d "$src/fiftyfivenm" ]; then
      analyse_list fiftyfivenm$(std_suffix $STD) <<EOF
$src/fiftyfivenm/fiftyfivenm_atoms.vhd
$src/fiftyfivenm/fiftyfivenm_components.vhd
EOF
    fi

    if [ -d "$src/cycloneiv" ]; then
      analyse_list cycloneiv$(std_suffix $STD) <<EOF
$src/cycloneiv/cycloneiv_atoms.vhd
$src/cycloneiv/cycloneiv_components.vhd
$src/cycloneiv_hssi/cycloneiv_hssi_components.vhd
$src/cycloneiv_hssi/cycloneiv_hssi_atoms.vhd
EOF
    fi

    if [ -d "$src/cycloneiv_hssi" ]; then
      analyse_list cycloneiv$(std_suffix $STD) <<EOF
$src/cycloneiv_hssi/cycloneiv_hssi_components.vhd
$src/cycloneiv_hssi/cycloneiv_hssi_atoms.vhd
EOF
    fi

    if [ -d "$src/cycloneive" ]; then
      analyse_list cycloneive$(std_suffix $STD) <<EOF
$src/cycloneive/cycloneive_atoms.vhd
$src/cycloneive/cycloneive_components.vhd
EOF
    fi

    if [ -d "$src/cyclonev" ]; then
      analyse_list cyclonev$(std_suffix $STD) <<EOF
$src/cyclonev/cyclonev_atoms.vhd
$src/cyclonev/cyclonev_components.vhd
EOF
    fi

    if [ -d "$src/cyclonev_hssi" ]; then
      analyse_list cyclonev$(std_suffix $STD) <<EOF
$src/cyclonev_hssi/cyclonev_hssi_components.vhd
$src/cyclonev_hssi/cyclonev_hssi_atoms.vhd
EOF
    fi

    if [ -d "$src/cyclone10lp" ]; then
      analyse_list cyclone10lp$(std_suffix $STD) <<EOF
$src/cyclone10lp/cyclone10lp_atoms.vhd
$src/cyclone10lp/cyclone10lp_components.vhd
EOF
    fi

    if [ -d "$src/arriaii" ]; then
      analyse_list arriaii$(std_suffix $STD) <<EOF
$src/arriaii/arriaii_atoms.vhd
$src/arriaii/arriaii_components.vhd
EOF
    fi

    if [ -d "$src/arriaii_hssi" ]; then
      analyse_list arriaii$(std_suffix $STD) <<EOF
$src/arriaii_hssi/arriaii_hssi_components.vhd
$src/arriaii_hssi/arriaii_hssi_atoms.vhd
EOF
    fi

    # The PCIe hard IP libraries are ambiguous in VHDL-2008 (see above)
    if [ "$STD" = 1993 ]; then
      for fam in cycloneiv arriaii; do
        if [ -d "$src/${fam}_pcie_hip" ]; then
          analyse_list ${fam}_pcie_hip$(std_suffix $STD) <<EOF
$src/${fam}_pcie_hip/${fam}_pcie_hip_components.vhd
$src/${fam}_pcie_hip/${fam}_pcie_hip_atoms.vhd
EOF
        fi
      done
    fi

  done

else
  cat >&2 <<EOF
Could not find Altera simulation library sources in:
  $QUARTUS_ROOTDIR/eda/sim_lib
  $QUARTUS_ROOTDIR/questa_fse/intel/vhdl/src/altera

Ensure QUARTUS_ROOTDIR points at a valid Quartus installation directory.

EOF
  exit 1
fi
