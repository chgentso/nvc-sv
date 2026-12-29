set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_ENGINE NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_regdce.vhd
nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_regdce.sv

# Portless SV root instantiating a fused VHDL child (0 SV-side binds):
# __svcore_register must not be eliminated by MIR DCE before child $core_find.
nvc --std=2008 -e regdce_svtop -r regdce_svtop
nvc --std=2008 --sv-engine=core --vhdl-engine=core -e regdce_svtop -r regdce_svtop
nvc --std=2008 --sv-engine=core --vhdl-engine=core -r regdce_svtop

# VHDL region root with a defaulted null-range composite port (tree_ports > 0
# with 0 leaf binds) instantiating a VHDL child: $core_reg must stay live
# through both vcode_opt() and MIR DCE, including standalone -r reload.
nvc --std=2008 --vhdl-engine=core -e regdce_vtop -r regdce_vtop
nvc --std=2008 --vhdl-engine=core -r regdce_vtop
