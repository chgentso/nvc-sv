set -xe

# Designs of the fuzz tier S1P (netlists of table cells with module paths)
# which gave other results in the islands (a) and in svsim (b) than in the
# kernel while the logic driving the sources of the paths ran in them: the
# delay of a path depends on the changes of its source in a time step,
# zero-delay glitches included, so that logic and the modules beside the
# modules with paths stay in the kernel.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

run() {
  local tag=$1 opt=$2
  nvc --work=w$tag -a $TESTDIR/regress/vlog_path6${tag}_dut.sv \
      $TESTDIR/regress/vlog_path6${tag}_tb.sv -e $opt fz_tb
  nvc --work=w$tag -r --stop-time=2us fz_tb > $tag.raw 2>&1 || true
  grep '^FZ' $tag.raw > $tag.txt
}

for c in a b; do
  nvc --work=o$c -a $TESTDIR/regress/vlog_path6${c}_dut.sv \
      $TESTDIR/regress/vlog_path6${c}_tb.sv -e --rtl-islands=off fz_tb
  nvc --work=o$c -r --stop-time=2us fz_tb > o$c.raw 2>&1 || true
  grep '^FZ' o$c.raw > o$c.txt
  test -s o$c.txt
  run $c ""
  diff -u o$c.txt $c.txt
  nvc --work=f$c -a $TESTDIR/regress/vlog_path6${c}_dut.sv \
      $TESTDIR/regress/vlog_path6${c}_tb.sv -e --sv-engine=fast fz_tb
  nvc --work=f$c -r --stop-time=2us fz_tb > f$c.raw 2>&1 || true
  grep '^FZ' f$c.raw > f$c.txt
  diff -u o$c.txt f$c.txt
done
