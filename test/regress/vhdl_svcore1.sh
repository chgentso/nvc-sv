set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore1.vhd

# Reference run with VHDL core engine disabled
nvc --std=2008 --vhdl-engine=off -e vhdl_svcore1
nvc --std=2008 -r vhdl_svcore1 > ref_out.txt 2> raw_ref_err.txt
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# Elaborate once with --vhdl-engine=core and verify DUT lowered to svcore
NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore1 > elab.log 2>&1
grep -q 'VHDL-CORE: lowered .*U_DUT' elab.log

# Reuse .elab.mir across --threads=1,2,4 and verify bit-identical output vs reference
for t in 1 2 4; do
  nvc --std=2008 -r --threads=$t vhdl_svcore1 > out_t${t}.txt 2> raw_err_t${t}.txt
  grep -v '^\*\* Debug:' raw_err_t${t}.txt > err_t${t}.txt
  diff -u ref_out.txt out_t${t}.txt
  diff -u ref_err.txt err_t${t}.txt
done

# Verify --wave (FST) works cleanly under --threads=4
nvc --std=2008 -r --threads=4 --wave=wave_t4.fst --format=fst vhdl_svcore1 > out_wave.txt 2> raw_err_wave.txt
grep -v '^\*\* Debug:' raw_err_wave.txt > err_wave.txt
diff -u ref_out.txt out_wave.txt
diff -u ref_err.txt err_wave.txt
test -s wave_t4.fst

grep -q 'OBS_BANNER_T0' err_t1.txt
grep -q 'DONE' err_t1.txt
