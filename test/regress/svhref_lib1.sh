set -x

# A hierarchical reference to a module that is in the library but not part
# of the design gets a hint, one to a name that is not a module does not

cat >href_lib1.v <<'EOF2'
module gl;
  reg flag = 0;
endmodule

module href_lib1;
  reg q;
  initial begin
    q = gl.flag;
    q = nosuch.flag;
  end
endmodule

module href_lib2;
  reg q;
  initial q = gl.flag;
endmodule
EOF2

nvc -a href_lib1.v || exit 1
nvc -e href_lib1 >elab.log 2>&1 && exit 1
cat elab.log
grep -q "cannot find 'gl' in hierarchical identifier" elab.log || exit 1
grep -q "module gl exists in library WORK but is not part of the design: add it as a top-level unit" elab.log || exit 1
grep -q "cannot find 'nosuch' in hierarchical identifier" elab.log || exit 1
[ "$(grep -c "exists in library" elab.log)" = 1 ] || exit 1

# As a top-level unit it is found
nvc -e href_lib2 gl >elab2.log 2>&1 || { cat elab2.log; exit 1; }
exit 0
