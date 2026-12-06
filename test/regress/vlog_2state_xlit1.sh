set -xe

# --2state=all: an x or z bit of a literal operand reads as 0 in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

src=$TESTDIR/regress/vlog_2state_xlit1.sv
gold=$TESTDIR/regress/gold/vlog_2state_xlit1.txt

nvc --work=woff -a $src -e --2state=all --rtl-islands=off vlog_2state_xlit1 -r 2>&1 \
    | nodebug > off.txt
nvc --work=wi -a $src -e --2state=all vlog_2state_xlit1 -r 2>&1 | nodebug > isl.txt
nvc --work=wf -a $src -e --2state=all --sv-engine=fast vlog_2state_xlit1 -r 2>&1 \
    | nodebug > fast.txt

diff -u $gold off.txt
diff -u $gold isl.txt
diff -u $gold fast.txt
