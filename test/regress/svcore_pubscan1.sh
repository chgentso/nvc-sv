set -xe

# With --wave a core region has hundreds of materialised nets and the
# publish of the nets of a step is pre-filtered by a compare with the values
# last published.  The waveform of the core engine (also with --2state
# regions and x values) equals that of --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/svcore_pubscan1.sv \
    -e --rtl-islands=off svcore_pubscan1 \
    -r --wave=off.vcd --format=vcd > off.raw 2>&1
nvc --work=wc -a $TESTDIR/regress/svcore_pubscan1.sv \
    -e --sv-engine=core svcore_pubscan1 \
    -r --stats --wave=core.vcd --format=vcd > core.raw 2>&1
grep -q '^SVCORE-RT: regions=' core.raw
grep -a '^q ' off.raw > off.q
grep -a '^q ' core.raw > core.q
test -s off.q
diff -u off.q core.q

# Values of the nets declared in the module under test
for n in off core; do
   sed '/^\$date/,/^\$end/d' $n.vcd > $n.n
done
fstdump_vcd() { :; }
nvc --work=wc -r --wave=core.fst svcore_pubscan1 > /dev/null 2>&1
nvc --work=woff -r --wave=off.fst svcore_pubscan1 > /dev/null 2>&1
for n in off core; do
   fstdump $n.fst | sed '/^\$date/,/^\$end/d' | grep -E ' svcore_pubscan1\.u\.g\[[0-9]+\]\.(r|w|s|t)\[' | sort > $n.sig
done
test $(wc -l < off.sig) -gt 500
diff -u off.sig core.sig
