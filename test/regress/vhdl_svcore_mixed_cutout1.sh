set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_ENGINE NVC_SV_CORE_DUMP NVC_SIM_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_cutout1.vhd
nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_cutout1.sv

# Reference run with both engines in baseline mode
nvc --std=2008 --sv-engine=islands --vhdl-engine=off -e tb_mixed_cutout1
nvc --std=2008 -r tb_mixed_cutout1 > ref_out.txt 2> raw_ref_err.txt
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# Mixed cutout run with both engines in core mode
NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=core --vhdl-engine=core -e tb_mixed_cutout1 > elab.log 2>&1
nvc --std=2008 -r tb_mixed_cutout1 > core_out.txt 2> raw_core_err.txt
grep -v '^\*\* Debug:' raw_core_err.txt > core_err.txt

diff -u ref_out.txt core_out.txt
diff -u ref_err.txt core_err.txt

# Verify Direction A: SV parent lowered into svcore cutting out VHDL child
grep -q 'region\[.*\] WORK\.tb_mixed_cutout1\.u_svp' elab.log
# Verify Direction B: VHDL parent lowered into svcore cutting out SV child
grep -q 'VHDL-CORE: lowered WORK\.tb_mixed_cutout1\.u_vhp' elab.log
grep -q 'DONE' core_out.txt
