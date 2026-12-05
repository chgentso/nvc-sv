set -xe

# Unconnected output ports below a parent run by svsim are not published
# (svsim_unconn1.sv, svsim_boundary_pub): output equal to --rtl-islands=off,
# fewer published nets than with every port published

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_unconn1.sv \
    -e --rtl-islands=off svsim_unconn1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_unconn1.sv -e --sv-engine=fast \
    svsim_unconn1
# --access=full: hidden nets (--access=auto) are not published either
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r --access=full svsim_unconn1 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_unconn1.txt off.txt
diff -u off.txt f.txt

# Published: hl and q2 (ports of the instance below the testbench), u0.y
# (the concatenation, connected by the kernel as its parts are
# variables), u1.n (slice of w), u1.dbg (hierarchical name); not u0.dbg,
# u0.n and u1.y, nor lo and hi, which the kernel writes and svsim reads
grep -q '^SVSIM-RT: .* pub=5 dead=0 hidden=0$' f.raw
