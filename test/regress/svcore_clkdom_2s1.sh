set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_THREADS NVC_SIM_THREADS NVC_SV_CORE_4S

# 4-state mode: lazy _4s handle resolution on X-bailout at T=1 and T=4
nvc -a $TESTDIR/regress/svcore_clkdom_2s1.sv
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e svcore_clkdom_2s1 > elab4.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' elab4.log

NVC_SV_ENGINE=core nvc -r --threads=1 svcore_clkdom_2s1 > out4_t1.raw 2> out4_t1.err
tr -d '\r' < out4_t1.raw > out4_t1.txt
NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc -r --threads=4 svcore_clkdom_2s1 > out4_t4.raw 2> out4_t4.err
tr -d '\r' < out4_t4.raw > out4_t4_raw.txt
grep -E '^SVCORE-MT: region\[0\] threads=[2-9]' out4_t4_raw.txt
grep -v '^SVCORE-' out4_t4_raw.txt > out4_t4.txt
diff -u out4_t1.txt out4_t4.txt
grep -q '^AFTER_X .*x' out4_t1.txt
grep -q '^DONE$' out4_t1.txt

# Eager _4s mode (NVC_SV_CORE_4S=1) at T=1 and T=4
NVC_SV_ENGINE=core NVC_SV_CORE_4S=1 nvc -r --threads=1 svcore_clkdom_2s1 > out4e_t1.raw 2> out4e_t1.err
tr -d '\r' < out4e_t1.raw > out4e_t1.txt
NVC_SV_ENGINE=core NVC_SV_CORE_4S=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc -r --threads=4 svcore_clkdom_2s1 > out4e_t4.raw 2> out4e_t4.err
tr -d '\r' < out4e_t4.raw > out4e_t4.txt
diff -u out4_t1.txt out4e_t1.txt
diff -u out4_t1.txt out4e_t4.txt

# 2-state mode: skip _4s handles completely, still handle async resets at T=1 and T=4
nvc --2state=all -a $TESTDIR/regress/svcore_clkdom_2s1.sv
NVC_SV_ENGINE=core nvc --2state=all -e svcore_clkdom_2s1
NVC_SV_ENGINE=core nvc --2state=all -r --threads=1 svcore_clkdom_2s1 > out2_t1.raw 2> out2_t1.err
tr -d '\r' < out2_t1.raw > out2_t1.txt
NVC_SV_ENGINE=core NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc --2state=all -r --threads=4 svcore_clkdom_2s1 > out2_t4.raw 2> out2_t4.err
tr -d '\r' < out2_t4.raw > out2_t4.txt
diff -u out2_t1.txt out2_t4.txt
grep -q '^DONE$' out2_t1.txt
# Pre-reset, after-rstb, after-rsta, and recover must match 4-state bit-exact
grep -E '^(PRE_RST|AFTER_RSTB|AFTER_RSTA|RECOVER|DONE)' out4_t1.txt > exp.txt
grep -E '^(PRE_RST|AFTER_RSTB|AFTER_RSTA|RECOVER|DONE)' out2_t1.txt > got.txt
diff -u exp.txt got.txt
