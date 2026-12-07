set -xe

# Package-wrapped uvm_hdl_* calls keep the access plan alive after reset so
# arena-only flops read/deposit accurately and dead nets report not visible;
# delayed $dumpvars, --wave and --cover run cleanly when the plan is released.

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' || true
}

nvc --work=w1 -a $TESTDIR/regress/vis_hdl3.sv
nvc --work=w1 -e --sv-engine=fast vis_hdl3
NVC_LEAF_DESC=1 nvc --work=w1 -r vis_hdl3 2>&1 | out > pkg.txt
grep -q '^read r: ok=1 value=12 q=13' pkg.txt
grep -q '^deposit r: ok=1 value=30 q=31' pkg.txt
grep -q '^read unused: ok=0' pkg.txt
grep -q 'signal vis_hdl3.u.unused is not visible; rerun with --access=r:vis_hdl3.u.\*' pkg.txt

# Delayed $dumpvars + --wave + --cover (no uvm_hdl_* or PLI plugins)
nvc --work=w2 -a $TESTDIR/regress/vis_hdl3.sv
nvc --work=w2 -e --sv-engine=fast --cover=statement,toggle vis_hdl3_late
NVC_LEAF_DESC=1 nvc --work=w2 -r --wave=late.fst vis_hdl3_late 2>&1 | out > late.txt
grep -q '^late q=26' late.txt
test -s late.fst
