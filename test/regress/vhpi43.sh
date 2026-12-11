set -xe

# Four levels of alternating languages: a VHDL top level, a Verilog module
# instantiated as a component, a VHDL entity instantiated by that module and
# a Verilog module instantiated by the entity.  test/vhpi/vhpi43.c reaches
# every level through VHPI by descending and by full name, reads, forces
# and watches objects at each level.  Every island mode must log what
# --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

probe_modes vhpi_test vhpi43 $TESTDIR/regress/vhpi43.vhd \
  $TESTDIR/regress/vhpi43.sv
