set -xe

# The ports of a Verilog module instantiated as a component below a VHDL
# top level are seen through VHPI with the VHDL types of the component: a
# value deposited or forced on an input port reaches the Verilog module, a
# value put on an output port reaches the VHDL design, reads and value
# change callbacks see the values of the VHDL design (test/vhpi/vhpi39.c
# checks them).  Every island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

probe_modes vhpi_test vhpi39 $TESTDIR/regress/vhpi39.sv \
  $TESTDIR/regress/vhpi39.vhd
