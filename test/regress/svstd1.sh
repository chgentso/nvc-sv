set -xe

# SystemVerilog --sv-std={2005,2009,2012,2017,2023} standard revision mode:
#   1. Syntax gating for 2023 / 2012 / 2009 features with clear diagnostics
#   2. Automatic .sv/.svh keyword sync (without explicit --keywords)
#   3. Mixed-standard units coexisting in a single work library with per-unit
#      always_comb unpacked-array/memory sensitivity across all SV engines

# --- 1. IEEE 1800-2023 syntax gating ---

cat > soft_union.sv <<'EOF'
module soft_union;
  typedef union soft packed {
    logic [7:0]  a;
    logic [15:0] b;
  } u_t;
  u_t u;
  initial begin
    u.b = 16'h1234;
    if (u.a !== 8'h34) $fatal(1, "bad soft union: %h", u.a);
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2017 -a soft_union.sv 2>err.txt; then
  echo "ERROR: expected union soft to fail under --sv-std=2017"
  exit 1
fi
grep -q -- "--sv-std=2023" err.txt

if nvc --work=w_gate -a --sv-std=1800-2017 soft_union.sv 2>err.txt; then
  echo "ERROR: expected union soft to fail under -a --sv-std=1800-2017"
  exit 1
fi
grep -q -- "--sv-std=2023" err.txt

nvc --work=w_ok23 --sv-std=2023 -a soft_union.sv -e soft_union -r soft_union | grep -q '^PASSED$'
nvc --work=w_def -a soft_union.sv -e soft_union -r soft_union | grep -q '^PASSED$'

cat > override_spec.sv <<'EOF'
module override_spec;
  class Base;
    virtual function :initial int f(); return 1; endfunction
  endclass
  class :final Derived extends Base;
    virtual function :extends :final int f(); return 2; endfunction
  endclass
  initial begin
    Derived d = new();
    if (d.f() !== 2) $fatal(1, "bad override: %0d", d.f());
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2017 -a override_spec.sv 2>err.txt; then
  echo "ERROR: expected :initial/:extends/:final to fail under --sv-std=2017"
  exit 1
fi
grep -q -- "--sv-std=2023" err.txt

nvc --work=w_ok23 -a --sv-std=1800-2023 override_spec.sv -e override_spec -r override_spec | grep -q '^PASSED$'

cat > type_restrict.sv <<'EOF'
module type_restrict #(parameter type enum E = enum { A, B });
  E x = A;
  initial $display("PASSED");
endmodule
EOF

if nvc --work=w_gate --sv-std=2017 -a type_restrict.sv 2>err.txt; then
  echo "ERROR: expected type parameter restriction to fail under --sv-std=2017"
  exit 1
fi
grep -q -- "--sv-std=2023" err.txt

nvc --work=w_ok23 --sv-std=2023 -a type_restrict.sv -e type_restrict -r type_restrict | grep -q '^PASSED$'

cat > arr_map.sv <<'EOF'
module arr_map;
  int a[3] = '{1, 2, 3};
  int q[$];
  initial begin
    q = a.map(x) with (x * 2);
    if (q.size() != 3 || q[2] != 6) $fatal(1, "bad map");
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2017 -a arr_map.sv 2>err.txt; then
  echo "ERROR: expected array map() to fail under --sv-std=2017"
  exit 1
fi
grep -q -- "--sv-std=2023" err.txt

nvc --work=w_ok23 -a arr_map.sv -e arr_map -r arr_map | grep -q '^PASSED$'

# --- 2. IEEE 1800-2012 & 1800-2009 syntax gating ---

cat > feat2012.sv <<'EOF'
module feat2012;
  interface class IC;
    pure virtual function int get();
  endclass
  class C implements IC;
    virtual function int get(); return 7; endfunction
  endclass
  initial begin
    C c = new();
    if (c.get() !== 7) $fatal(1, "bad interface class");
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2009 -a feat2012.sv 2>err.txt; then
  echo "ERROR: expected interface class to fail under --sv-std=2009"
  exit 1
fi
grep -q -- "--sv-std=2012" err.txt

nvc --work=w_ok12 --sv-std=2012 -a feat2012.sv -e feat2012 -r feat2012 | grep -q '^PASSED$'

cat > nettype2012.sv <<'EOF'
module nettype2012;
  nettype real rnet;
  rnet r;
  interconnect ic;
  initial $display("PASSED");
endmodule
EOF

if nvc --work=w_gate --sv-std=2009 -a --keywords=1800-2012 nettype2012.sv 2>err.txt; then
  echo "ERROR: expected nettype/interconnect to fail under --sv-std=2009"
  exit 1
fi
grep -q -- "--sv-std=2012" err.txt

nvc --work=w_ok12 --sv-std=2012 -a nettype2012.sv -e nettype2012 -r nettype2012 | grep -q '^PASSED$'

cat > soft2012.sv <<'EOF'
module soft2012;
  class C;
    rand int x;
    constraint c { soft x == 5; }
  endclass
  initial begin
    C obj = new();
    if (!obj.randomize() || obj.x != 5) $fatal(1, "bad soft constraint");
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2009 -a --keywords=1800-2012 soft2012.sv 2>err.txt; then
  echo "ERROR: expected soft constraint to fail under --sv-std=2009"
  exit 1
fi
grep -q -- "--sv-std=2012" err.txt

nvc --work=w_ok12 --sv-std=2012 -a soft2012.sv -e soft2012 -r soft2012 | grep -q '^PASSED$'

cat > feat2009.sv <<'EOF'
checker my_chk;
endchecker
module feat2009;
  let dbl(x) = x + x;
  my_chk u_chk();
  initial begin
    if (dbl(3) !== 6) $fatal(1, "bad let");
    $display("PASSED");
  end
endmodule
EOF

if nvc --work=w_gate --sv-std=2005 -a feat2009.sv 2>err.txt; then
  echo "ERROR: expected checker/let declaration to fail under --sv-std=2005"
  exit 1
fi
grep -q -- "--sv-std=2009" err.txt

nvc --work=w_ok09 --sv-std=2009 -a feat2009.sv -e feat2009 -r feat2009 | grep -q '^PASSED$'

# Invalid revision fails cleanly
if nvc --work=w_gate --sv-std=1999 -a feat2009.sv 2>err.txt; then
  echo "ERROR: expected --sv-std=1999 to fail"
  exit 1
fi
grep -q "invalid SystemVerilog standard revision" err.txt

# --- 3. Keyword sync without explicit --keywords ---

cat > kw2005.sv <<'EOF'
module kw2005;
  logic [7:0] soft;
  logic [7:0] checker;
  logic [7:0] implements;
  logic [7:0] nettype;
  logic [7:0] unique0;
  initial begin
    soft = 8'd1;
    checker = 8'd2;
    implements = 8'd3;
    nettype = 8'd4;
    unique0 = 8'd5;
    if (soft + checker + implements + nettype + unique0 !== 8'd15)
      $fatal(1, "bad sum");
    $display("PASSED");
  end
endmodule
EOF

nvc --work=w_kw --sv-std=2005 -a -Werror kw2005.sv -e kw2005 -r kw2005 | grep -q '^PASSED$'

# Plain .v files keep 1364-2001 default keywords even under --sv-std=2017
cat > legacy.v <<'EOF'
module legacy_v;
  reg [7:0] logic;
  initial begin
    logic = 8'h5a;
    if (logic !== 8'h5a) $fatal(1, "bad legacy .v");
    $display("PASSED");
  end
endmodule
EOF

nvc --work=w_kw --sv-std=2017 -a legacy.v -e legacy_v -r legacy_v | grep -q '^PASSED$'

# --- 4. Mixed-standard single-library test (per-unit always_comb sensitivity) ---

cat > child_2017.sv <<'EOF'
package pkg_2017;
  localparam int OFF = 0;
endpackage

module child_2017 #(parameter int BASE = 0) (
  input  logic       we,
  input  logic [1:0] waddr,
  input  logic [7:0] wdata,
  input  logic [1:0] raddr,
  output logic [7:0] rdata,
  output logic [7:0] gen_rdata
);
  import pkg_2017::*;
  logic [7:0] mem [0:3];

  initial begin
    mem[0] = 8'h11;
    mem[1] = 8'h33;
    mem[2] = 8'h55;
    mem[3] = 8'h77;
  end

  always @(posedge we) begin
    mem[waddr] <= wdata;
  end

  // Under --sv-std=2017, non-constant select mem[raddr] in always_comb is
  // sensitive to raddr only, not to writes to mem.  Include a parameter
  // offset so elaboration folds and rebuilds the sensitivity list too.
  always_comb rdata = mem[raddr + BASE + OFF];

  if (1) begin : g_blk
    always_comb gen_rdata = mem[raddr + BASE];
  end
endmodule
EOF

cat > parent_2023.sv <<'EOF'
module parent_2023;
  logic       we    = 1'b0;
  logic [1:0] waddr = 2'd0;
  logic [7:0] wdata = 8'h00;
  logic [1:0] raddr = 2'd0;
  logic [7:0] child_out, child_gen_out;

  child_2017 u_child (
    .we        (we),
    .waddr     (waddr),
    .wdata     (wdata),
    .raddr     (raddr),
    .rdata     (child_out),
    .gen_rdata (child_gen_out)
  );

  // Identical memory pattern in the 2023 parent: always_comb IS sensitive
  // to writes to pmem (IEEE 1800-2023 9.2.2.2.1).
  logic [7:0] pmem [0:3];
  logic [7:0] parent_out;

  initial begin
    pmem[0] = 8'h11;
    pmem[1] = 8'h33;
    pmem[2] = 8'h55;
    pmem[3] = 8'h77;
  end

  always @(posedge we) begin
    pmem[waddr] <= wdata;
  end

  always_comb parent_out = pmem[raddr];

  initial begin
    #1;
    if (child_out !== 8'h11 || child_gen_out !== 8'h11 || parent_out !== 8'h11)
      $fatal(1, "t1 mismatch: child=%h gen=%h parent=%h",
             child_out, child_gen_out, parent_out);

    // Update mem[0] while raddr stays 0:
    //   - parent (2023) MUST re-evaluate and see 8'h22
    //   - child  (2017) MUST keep 8'h11 until raddr changes
    waddr = 2'd0;
    wdata = 8'h22;
    #1 we = 1'b1;
    #1 we = 1'b0;
    #1;
    if (parent_out !== 8'h22)
      $fatal(1, "t2 parent (2023) did not wake on mem write: got %h", parent_out);
    if (child_out !== 8'h11 || child_gen_out !== 8'h11)
      $fatal(1, "t2 child (2017) woke on mem write: child=%h gen=%h",
             child_out, child_gen_out);

    // Change raddr to 1 -> both must update to 8'h33
    raddr = 2'd1;
    #1;
    if (child_out !== 8'h33 || child_gen_out !== 8'h33 || parent_out !== 8'h33)
      $fatal(1, "t3 mismatch: child=%h gen=%h parent=%h",
             child_out, child_gen_out, parent_out);

    // Change raddr back to 0 -> child now sees 8'h22 as well
    raddr = 2'd0;
    #1;
    if (child_out !== 8'h22 || child_gen_out !== 8'h22 || parent_out !== 8'h22)
      $fatal(1, "t4 mismatch: child=%h gen=%h parent=%h",
             child_out, child_gen_out, parent_out);

    $display("PASSED");
    $finish;
  end
endmodule
EOF

# Separate invocations into the SAME work library, tested across all SV engines
nvc --work=w_mix -a --sv-std=2017 child_2017.sv
nvc --work=w_mix -a --sv-std=2023 parent_2023.sv

for eng in "--sv-engine=auto" "--sv-engine=core" "--sv-engine=fast" "--sv-engine=islands" "--rtl-islands=off"; do
  nvc --work=w_mix $eng -e parent_2023 -r parent_2023 | grep -q '^PASSED$'
done

# Chained single invocation with per-command -a --sv-std=...
nvc --work=w_chain -a --sv-std=2017 child_2017.sv -a --sv-std=2023 parent_2023.sv -e parent_2023 -r parent_2023 | grep -q '^PASSED$'
