set -xe

# Instances of one parameterised module whose output port is connected to a
# select of a net (or a concatenation) each get their own wave handle: the
# ports and the variables below them used to be folded onto the data of the
# first instance.  The same VCD must come from every engine.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS

# Prints the identifier code of each variable as "scope.name code" and the
# last value of each code as "code = value"
vars() {
  awk '
    /^\$scope/ { path[n++] = $3 }
    /^\$upscope/ { n-- }
    /^\$var/ { s = ""; for (i = 0; i < n; i++) s = s path[i] "."
               print s $5, $4 }
    /^b[01xz]+ / { last[$2] = $1 }
    /^[01xz]./ { last[substr($0, 2)] = substr($0, 1, 1) }
    END { for (c in last) print "VAL " c, last[c] }' $1 | sort
}

check() {
  f=$1
  vars $f > $f.vars
  id() { awk -v n="vlog_wave_alias1.$1" '$1 == n { print $2 }' $f.vars; }
  w0=$(id 'w0.dout[2:0]')
  g0=$(id 'g[0].w.dout[2:0]')
  g1=$(id 'g[1].w.dout[2:0]')
  d0=$(id 'g[0].w.dffs.dout[2:0]')
  d1=$(id 'g[1].w.dffs.dout[2:0]')
  test -n "$w0" -a -n "$g0" -a -n "$g1"
  test "$w0" != "$g0" -a "$w0" != "$g1" -a "$g0" != "$g1"
  test "$d0" = "$g0" -a "$d1" = "$g1"
  # g[1] is fed with 5 and g[0] with the counter, which ends at 6 (b110)
  grep -Fqx "VAL $g1 b101" $f.vars
  grep -Fqx "VAL $g0 b110" $f.vars
}

run() {
  tag=$1; shift
  rm -rf $tag; mkdir $tag
  (cd $tag
   nvc --work=w -a $TESTDIR/regress/vlog_wave_alias1.sv -e "$@" \
       vlog_wave_alias1 -r --wave=a.vcd --format=vcd > /dev/null 2>&1
   nvc --work=w -r --wave=a.fst vlog_wave_alias1 > /dev/null 2>&1
   fstdump a.fst > f.vcd)
  check $tag/a.vcd
  # fstdump lists the changes by name
  last() { grep -F " vlog_wave_alias1.$1 " $tag/f.vcd | tail -n 1 | cut -d' ' -f3; }
  test "$(last 'g[0].w.dout[2:0]')" = 110
  test "$(last 'g[1].w.dout[2:0]')" = 101
  test "$(last 'w0.dout[2:0]')" = 110
  grep -Fq 'vlog_wave_alias1.g[1].w.dffs.dout[2:0] is aliased to dout[2:0]' \
     $tag/f.vcd
}

run kern --rtl-islands=off
run isl
run fast --sv-engine=fast
NVC_SV_ENGINE=core run core
