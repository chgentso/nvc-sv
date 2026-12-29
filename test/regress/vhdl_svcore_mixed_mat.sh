set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_ENGINE NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS
unset NVC_LOWER_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_mat.vhd
nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_mat.sv

# 1. Portless SV wrapper instantiating a VHDL entity with observer mat_nets
nvc --std=2008 -e mat_wrap_top -r mat_wrap_top
nvc --std=2008 --sv-engine=core --vhdl-engine=core -e mat_wrap_top -r mat_wrap_top

# 2. Driven hierarchy through nested SV wrappers (mat_tb -> u_outer [SV root]
#    -> u_mid [non-shim SV cutout_shell] -> u_fifo [VHDL shim + mat_fifo])
#    under both serial and parallel lowering, auto, core, and islands/off ref.
nvc --std=2008 --sv-engine=islands --vhdl-engine=off -e mat_tb -r mat_tb > ref.out
grep -q '^PASSED$' ref.out

NVC_LOWER_THREADS=1 nvc --std=2008 -e mat_tb -r mat_tb > auto1.out
grep -q '^PASSED$' auto1.out

NVC_LOWER_THREADS=4 nvc --std=2008 -e mat_tb -r mat_tb > auto4.out
grep -q '^PASSED$' auto4.out

NVC_LOWER_THREADS=1 nvc --std=2008 --sv-engine=core --vhdl-engine=core -e mat_tb -r mat_tb > core1.out
grep -q '^PASSED$' core1.out

NVC_LOWER_THREADS=4 nvc --std=2008 --sv-engine=core --vhdl-engine=core -e mat_tb -r mat_tb > core4.out
grep -q '^PASSED$' core4.out
