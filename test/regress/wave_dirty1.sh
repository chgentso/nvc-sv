set -e

# Verify --sv-engine=core write-site dirty marking produces an identical FST
# dump to the full producer-indexed scan (NVC_SVCORE_WAVE_DIRTY=0), across
# >64-bit nets, part-selects, NBA commits, X/Z transitions (2s <-> 4s),
# latches, async reset, shared (smap) units, force/release, and t=0 init.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
export NVC_SV_ENGINE=core

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a $TESTDIR/regress/wave_dirty1.sv -e wave_dirty1

# Test both with and without direct waveform feed
for wd in 1 0; do
  NVC_WAVE_DIRECT=$wd NVC_SVCORE_WAVE_DIRTY=0 nvc -r --wave=off_${wd}.fst wave_dirty1 > off_${wd}.txt 2>&1
  NVC_WAVE_DIRECT=$wd NVC_SVCORE_WAVE_DIRTY=1 nvc -r --wave=on_${wd}.fst  wave_dirty1 > on_${wd}.txt  2>&1
  grep -v '^SVCORE' off_${wd}.txt > off_${wd}.out
  grep -v '^SVCORE' on_${wd}.txt  > on_${wd}.out
  diff -u off_${wd}.out on_${wd}.out
  norm off_${wd}.fst > off_${wd}.dump
  norm on_${wd}.fst  > on_${wd}.dump
  diff -u off_${wd}.dump on_${wd}.dump
done

grep -q 'FINAL dout_w=' on_1.out
