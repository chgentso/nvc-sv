set -xe

# NVC_SVSIM_CENSUS prints a census of what hiding signals and optimising
# across instances could remove, and changes nothing else: the output
# equals that without it and that of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_CENSUS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^CENSUS' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_census1.sv \
    -e --rtl-islands=off svsim_census1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_census1.sv -e --sv-engine=fast \
    svsim_census1 -r 2>&1 | nodebug > f0.txt
NVC_SVSIM_CENSUS=1 nvc --work=wf -r svsim_census1 > c1.raw 2>&1
NVC_SVSIM_CENSUS=2 nvc --work=wf -r svsim_census1 > c2.raw 2>&1
nodebug < c1.raw > f1.txt
nodebug < c2.raw > f2.txt

diff -u $TESTDIR/regress/gold/svsim_census1.txt off.txt
diff -u off.txt f0.txt
diff -u off.txt f1.txt
diff -u off.txt f2.txt

# Nothing printed without the variable
! grep -q '^CENSUS' f0.txt

for f in c1.raw c2.raw; do
  grep -q '^CENSUS-DESIGN insts=4 ' $f
  grep -q '^CENSUS-VIS ' $f
  grep -q '^CENSUS-INLINE ' $f
  grep -q '^CENSUS-MEM ' $f
done

# The unread output is dead
sed -n 's/^CENSUS-VIS .* dead_total=\([0-9]*\) .*/\1/p' c1.raw > dead.txt
test "$(cat dead.txt)" -ge 1
grep -q '^CENSUS-CONST ' c1.raw

# Only the two unread outputs are dead: the writer of v is live through
# the bit selects of the port actuals that read it (slice links)
grep -q '^CENSUS-CONES class=dead n=2 ' c1.raw

# Run counts only at level 2: the registered output changed on every edge
grep -q '^CENSUS-DESIGN .* dyn=0' c1.raw
grep -q '^CENSUS-DESIGN .* dyn=1' c2.raw
sed -n 's/^CENSUS-CONES class=total .* runs=\([0-9]*\) .*/\1/p' c2.raw > runs.txt
test "$(cat runs.txt)" -ge 6
