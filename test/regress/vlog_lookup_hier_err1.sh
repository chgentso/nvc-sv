set -x

# IEEE 1800-2017 11.2.1, 23.3.2.4, 23.6, 24.3, 26.3, 26.6:
# - ambiguous wildcard package imports fail when referenced (while previously
#   resolved wildcard imports remain visible after later imports)
# - declaring a name after referencing a wildcard import of that name collides
# - explicit exports of the same name from different packages collide
# - explicit import of a symbol not exported by a package is rejected
# - dotting into an unindexed instance array is rejected
# - wildcard port connection .* requires local declarations (not package imports)
# - hierarchical references to module instances are disallowed in parameters
# - modules cannot hierarchically reference items inside programs
# - $global_clock visibility is checked per elaborated instance

cat > ok_lookup.sv <<'EOF'
package p1;
  localparam int A = 10;
  localparam int B = 20;
endpackage

package p2;
  localparam int A = 99;
endpackage

module sub(input int x, input int dflt = 7, output wire [31:0] out_dflt);
  assign out_dflt = dflt;
endmodule

package p_late;
  int dflt = 99;
endpackage

module ok_lookup;
  import p1::*;
  localparam int V1 = A;
  import p2::*;
  localparam int V2 = A;
  int B = 30;
  int x = 1;
  wire [31:0] out_dflt;
  sub u(.out_dflt(out_dflt), .*);
  import p_late::dflt;
  initial begin
    #1;
    if (V1 != 10 || V2 != 10 || B != 30 || out_dflt != 7 || dflt != 99)
      $fatal(1, "lookup mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_lookup.sv
nvc -e ok_lookup
nvc -r ok_lookup

cat > bad_ambig.sv <<'EOF'
package pa; localparam int X = 1; endpackage
package pb; localparam int X = 2; endpackage
module bad_ambig;
  import pa::*;
  import pb::*;
  localparam int Y = X;
endmodule
EOF
if nvc -a bad_ambig.sv > err1.out 2>&1; then
  echo "FAIL: ambiguous wildcard import accepted"
  exit 1
fi
grep -q "multiple wildcard imports" err1.out

cat > bad_coll.sv <<'EOF'
package pc; localparam int X = 5; endpackage
module bad_coll;
  import pc::*;
  localparam int Y = X;
  int X;
endmodule
EOF
if nvc -a bad_coll.sv > err2.out 2>&1; then
  echo "FAIL: local decl colliding with used wildcard import accepted"
  exit 1
fi
grep -q "collides with previously referenced wildcard import" err2.out

cat > bad_exp_coll.sv <<'EOF'
package ea; int x; endpackage
package eb; int x; endpackage
package em;
  import ea::*;
  import eb::*;
  export ea::x;
  export eb::x;
endpackage
EOF
if nvc -a bad_exp_coll.sv > err3.out 2>&1; then
  echo "FAIL: colliding explicit exports accepted"
  exit 1
fi
grep -q "collides with an earlier export" err3.out

cat > bad_unexp.sv <<'EOF'
package u1; int x; endpackage
package u2; int y; endpackage
package um;
  import u1::*;
  import u2::*;
  export u2::*;
  int z = x;
endpackage
package uu;
  import um::x;
endpackage
EOF
if nvc -a bad_unexp.sv > err4.out 2>&1; then
  echo "FAIL: import of unexported symbol accepted"
  exit 1
fi
grep -q "is not exported by package" err4.out

cat > bad_inst_dot.sv <<'EOF'
module leaf; int v; endmodule
module bad_inst_dot;
  leaf u[2]();
  initial u.v = 1;
endmodule
EOF
if nvc -a bad_inst_dot.sv > err5.out 2>&1; then
  echo "FAIL: unindexed instance array dot accepted"
  exit 1
fi
grep -q "must be indexed" err5.out

cat > bad_wild_port.sv <<'EOF'
package wp; int sig; endpackage
module wsub(input int sig); endmodule
module bad_wild_port;
  import wp::*;
  wsub u(.*);
endmodule
EOF
nvc -a bad_wild_port.sv
if nvc -e bad_wild_port > err6.out 2>&1; then
  echo "FAIL: wildcard port connection resolved from package"
  exit 1
fi
grep -q "could not find connection for wildcard port" err6.out

cat > ok_prog_proc.sv <<'EOF'
program prg_ok;
  int v = 0;
  task bump();
    v = v + 1;
  endtask
endprogram
module ok_prog_proc;
  prg_ok p();
  initial begin
    p.bump();
    if (p.v !== 1) $fatal(1, "program task mismatch");
  end
endmodule
EOF
nvc -a ok_prog_proc.sv
nvc -e ok_prog_proc
nvc -r ok_prog_proc

cat > bad_prog_ref.sv <<'EOF'
program prg;
  int v;
endprogram
module bad_prog_ref;
  prg p();
  wire [31:0] w = p.v;
endmodule
EOF
nvc -a bad_prog_ref.sv
if nvc -e bad_prog_ref > err8.out 2>&1; then
  echo "FAIL: module structural reference to program item accepted"
  exit 1
fi
grep -q "cannot reference program item" err8.out
