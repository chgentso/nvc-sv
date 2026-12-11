set -xe

# The nets and variables of a Verilog module instantiated as a component
# below a VHDL top level are VHPI signals of type std_ulogic or a
# constrained std_ulogic_vector: test/vhpi/vhpi41.c reads them, deposits,
# forces and releases values and counts value changes.  Every island mode
# must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

probe_modes vhpi_test vhpi41 $TESTDIR/regress/vhpi41.sv \
  $TESTDIR/regress/vhpi41.vhd
