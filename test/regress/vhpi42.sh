set -xe

# Real, string and array variables, a Verilog instance with its ports and a
# generate scope inside a Verilog module instantiated as a component below
# a VHDL top level are VHPI objects: test/vhpi/vhpi42.c lists them, reads,
# deposits, forces and releases values, uses element handles and counts
# value changes.  Every island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

probe_modes vhpi_test vhpi42 $TESTDIR/regress/vhpi42.sv \
  $TESTDIR/regress/vhpi42.vhd
