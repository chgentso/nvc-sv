set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

SRC="$TESTDIR/regress/vlog_island_gen_cmp1.sv"

nvc --work=w_off -a "$SRC" -e --rtl-islands=off vlog_island_gen_cmp1 -r vlog_island_gen_cmp1 2>&1 | tee off.txt
grep -q '^PASSED$' off.txt

nvc --work=w_def -a "$SRC" -e vlog_island_gen_cmp1 -r vlog_island_gen_cmp1 2>&1 | tee def.txt
grep -q '^PASSED$' def.txt

nvc --work=w_fast -a "$SRC" -e --sv-engine=fast vlog_island_gen_cmp1 -r --access=auto vlog_island_gen_cmp1 2>&1 | tee fast.txt
grep -q '^PASSED$' fast.txt

nvc --work=w_core -a "$SRC" -e --sv-engine=core vlog_island_gen_cmp1 -r vlog_island_gen_cmp1 2>&1 | tee core.txt
grep -q '^PASSED$' core.txt
