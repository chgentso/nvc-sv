set -xe

# SystemVerilog force and release take effect immediately (IEEE 1800-2017
# 10.6.2) also under --sv-engine=fast: a net svsim drives with a
# continuous assignment takes the value of its writer at once when it is
# released, a variable an always_comb block or a flip-flop writes keeps
# the forced value until it is next assigned.  The sources of the kernel
# and island tests give the same output as --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '^SVSIM' || true
}

for t in vlog_island_force_imm1 svforce_imm1 svforce_imm2 svforce_imm3; do
  nvc --work=o_$t -a $TESTDIR/regress/$t.sv -e --rtl-islands=off $t -r \
      2>&1 | nodebug > $t.off
  NVC_SVSIM_STATS=1 NVC_SVSIM_STRICT=1 NVC_RTL_ISLANDS=hier \
      nvc --work=f_$t -a $TESTDIR/regress/$t.sv -e --sv-engine=fast $t -r \
      > $t.raw 2>&1
  nodebug < $t.raw > $t.fast
  diff -u $t.off $t.fast
done

# The submodule of the island test runs in svsim
grep -q '^SVSIM: F_VLOG_ISLAND_FORCE_IMM1.VLOG_ISL_FIMM_SUB1#0 svsim' \
     vlog_island_force_imm1.raw
grep -q '^PASSED' vlog_island_force_imm1.fast
