set -xe

# Forward-declared SystemVerilog packages across `include wrappers,
# package-to-package dependencies, endpackage : label, scope refs without
# import, and multi-file -a invocations (preserving macro order and .v/.sv
# default keywords).

cat > defs.svh <<'EOF'
`define BASE_VAL 16'h002a
EOF

cat > pkg_a.sv <<'EOF'
package pkg_a;
  localparam int unsigned A_VAL = `BASE_VAL;
  typedef logic [15:0] word_t;
endpackage : pkg_a
EOF

cat > pkg_b.sv <<'EOF'
package pkg_b;
  // Forward reference to pkg_a via scope resolution without import
  localparam int unsigned B_VAL = pkg_a::A_VAL + 16'd8;
  typedef struct packed {
    pkg_a::word_t hi;
    pkg_a::word_t lo;
  } pair_t;
endpackage : pkg_b
EOF

cat > mod_top.sv <<'EOF'
module mod_top;
  import pkg_b::*;
  pair_t p;
  initial begin
    p.hi = pkg_a::A_VAL;
    p.lo = B_VAL;
    if (p.hi === 16'h002a && p.lo === 16'h0032)
      $display("PASSED");
    else
      $error("bad values: %h %h", p.hi, p.lo);
  end
endmodule
EOF

# 1. Single-compilation-unit `include wrapper (module before pkg_b before pkg_a)
cat > all_sources.sv <<'EOF'
`include "defs.svh"
`include "mod_top.sv"
`include "pkg_b.sv"
`include "pkg_a.sv"
EOF

nvc --work=w_inc -a all_sources.sv -e mod_top -r mod_top | grep -q '^PASSED$'

# 2. Multi-file -a (defs -> module -> pkg_b -> pkg_a)
nvc --work=w_multi -a defs.svh mod_top.sv pkg_b.sv pkg_a.sv -e mod_top -r mod_top | grep -q '^PASSED$'

# 3. Multi-file -a where a later file pulls in a package via `include
cat > wrap_pkg_a.sv <<'EOF'
`include "pkg_a.sv"
EOF

nvc --work=w_wrap -a defs.svh mod_top.sv pkg_b.sv wrap_pkg_a.sv -e mod_top -r mod_top | grep -q '^PASSED$'

# 4. Mixed .v (Verilog-2001 identifier 'logic') and .sv with forward package
cat > legacy_v.v <<'EOF'
module legacy_v(input wire in_a, output wire out);
  wire logic = in_a;
  assign out = logic;
endmodule
EOF

cat > mixed_top.sv <<'EOF'
module mixed_top;
  wire y;
  legacy_v u (.in_a(1'b1), .out(y));
  initial begin
    #1;
    if (y === 1'b1 && pkg_b::B_VAL === 50)
      $display("PASSED");
    else
      $error("mixed: y=%b B_VAL=%0d", y, pkg_b::B_VAL);
  end
endmodule
EOF

nvc --work=w_mix -a defs.svh legacy_v.v mixed_top.sv pkg_b.sv pkg_a.sv -e mixed_top -r mixed_top | grep -q '^PASSED$'
