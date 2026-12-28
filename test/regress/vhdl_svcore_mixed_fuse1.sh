set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_ENGINE NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_fuse1.vhd
nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_mixed_fuse1.sv

# 1. Baseline reference: islands / off
nvc --std=2008 --sv-engine=islands --vhdl-engine=off -e tb_mixed_fuse1
nvc --std=2008 -r tb_mixed_fuse1 > ref_out.txt 2> raw_ref_err.txt
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# 2. Default 9-state promote/demote fused mode
NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=core --vhdl-engine=core -e tb_mixed_fuse1 > elab.log 2>&1
nvc --std=2008 -r --stats tb_mixed_fuse1 > core_out_raw.txt 2> raw_core_err.txt
grep -v '^\*\* Debug:' raw_core_err.txt | grep -v '^\*\* Note: setup:' | grep -v '^ *funcs:' > core_err.txt
grep -q 'SVCORE-VHDL: promoted=6 demoted=0 mode=core regions_mode_b=0 regions_core=6' core_out_raw.txt
grep -v '^SVCORE-' core_out_raw.txt > core_out.txt

diff -u ref_out.txt core_out.txt
diff -u ref_err.txt core_err.txt

# Verify all 6 regions fused into 1 single core_region_t each
grep -q 'region\[.*\] WORK\.tb_mixed_fuse1\.u_svp:.*cut=0 mixed_fused=1' elab.log
grep -q 'region\[.*\] WORK\.tb_mixed_fuse1\.u_svvsv:.*cut=0 mixed_fused=1' elab.log
grep -q 'region\[.*\] WORK\.tb_mixed_fuse1\.u_rec:.*cut=0 mixed_fused=1' elab.log
grep -q 'region\[.*\] WORK\.tb_mixed_fuse1\.u_coex:.*cut=1 mixed_fused=1' elab.log
grep -q 'VHDL-CORE: lowered WORK\.tb_mixed_fuse1\.u_vhp.*promotable=1.*mixed_fused=1' elab.log
grep -q 'VHDL-CORE: lowered WORK\.tb_mixed_fuse1\.u_vhsvh.*promotable=1.*mixed_fused=1' elab.log

# 3. Direct unified 2-state from t=0
NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=core --vhdl-engine=core --2state=all -e tb_mixed_fuse1 > elab_2s.log 2>&1
nvc --std=2008 -r --stats tb_mixed_fuse1 > ts_out_raw.txt 2> raw_ts_err.txt
grep -v '^\*\* Debug:' raw_ts_err.txt | grep -v '^\*\* Note: setup:' | grep -v '^ *funcs:' > ts_err.txt
grep -q 'SVCORE-VHDL: promoted=6 demoted=0 mode=core regions_mode_b=0 regions_core=6' ts_out_raw.txt
grep -v '^SVCORE-' ts_out_raw.txt > ts_out.txt

diff -u ref_out.txt ts_out.txt
diff -u ref_err.txt ts_err.txt

# 4. Multi-threaded SVCORE-MT
NVC_THREADS=4 nvc --std=2008 --sv-engine=core --vhdl-engine=core -e tb_mixed_fuse1
NVC_THREADS=4 nvc --std=2008 -r tb_mixed_fuse1 > mt_out.txt 2> raw_mt_err.txt
grep -v '^\*\* Debug:' raw_mt_err.txt > mt_err.txt

diff -u ref_out.txt mt_out.txt
diff -u ref_err.txt mt_err.txt
grep -q 'DONE' core_out.txt
