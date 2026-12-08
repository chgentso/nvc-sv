set -xe

# Derived-clock merging with a polarity bit:
# - buffer (wire bclk = clk), inverter (wire iclk = ~clk),
#   xor-with-param (wire pclk = clk ^ INV_CLK for 0, 1, and 1'bx)
# - exact 4-state edge transitions (0/1/x/z) across all engines
# - force/release on a derived clock net disqualifies cleanly

unset NVC_SV_ENGINE NVC_ISLAND_FAST
export NVC_RTL_ISLANDS=hier

cat >dclk1.sv <<'EOF2'
`timescale 1ns/1ps

module dclk_cell #(parameter [0:0] INV_CLK = 1'b0) (
  input  wire clk,
  input  wire d,
  output reg  qp = 1'b0,
  output reg  qn = 1'b0
);
  wire pclk = clk ^ INV_CLK;
  always @(posedge pclk) qp <= d;
  always @(negedge pclk) qn <= ~d;
endmodule

module dclk_buf_inv (
  input  wire clk,
  input  wire d,
  output reg  qb = 1'b0,
  output reg  qi = 1'b0
);
  wire bclk = clk;
  wire iclk = ~clk;
  always @(posedge bclk) qb <= d;
  always @(posedge iclk) qi <= d;
endmodule

module top;
  reg clk = 1'b0;
  reg d = 1'b0;
  wire qp0, qn0, qp1, qn1, qpx, qnx, qb, qi;

  dclk_cell #(.INV_CLK(1'b0)) u0 (.clk(clk), .d(d), .qp(qp0), .qn(qn0));
  dclk_cell #(.INV_CLK(1'b1)) u1 (.clk(clk), .d(d), .qp(qp1), .qn(qn1));
  dclk_cell #(.INV_CLK(1'bx)) ux (.clk(clk), .d(d), .qp(qpx), .qn(qnx));
  dclk_buf_inv ubi (.clk(clk), .d(d), .qb(qb), .qi(qi));

  task step(input reg next_clk, input reg next_d);
    begin
      d = next_d;
      #2 clk = next_clk;
      #3 $display("t=%0t clk=%b d=%b p0=%b%b p1=%b%b px=%b%b bi=%b%b",
                  $time, clk, d, qp0, qn0, qp1, qn1, qpx, qnx, qb, qi);
    end
  endtask

  initial begin
    #5;
    // Exercise all 4-state edge transitions: 0, 1, x, z
    step(1'b1, 1'b1);  // 0->1
    step(1'b0, 1'b0);  // 1->0
    step(1'bx, 1'b1);  // 0->x
    step(1'b1, 1'b0);  // x->1
    step(1'bx, 1'b1);  // 1->x
    step(1'b0, 1'b0);  // x->0
    step(1'bz, 1'b1);  // 0->z
    step(1'b1, 1'b0);  // z->1
    step(1'bz, 1'b1);  // 1->z
    step(1'b0, 1'b0);  // z->0
    step(1'bx, 1'b1);  // 0->x
    step(1'bz, 1'b0);  // x->z (no edge!)
    step(1'bx, 1'b1);  // z->x (no edge!)
    step(1'b1, 1'b1);  // x->1
    step(1'b0, 1'b0);  // 1->0
    $display("DONE");
    $finish;
  end
endmodule
EOF2

run_eng() {
  local tag=$1; shift
  nvc --work=w_$tag -a dclk1.sv -e "$@" top
  nvc --work=w_$tag -r top >$tag.raw 2>&1
  grep -E '^(t=|DONE)' $tag.raw > $tag.txt
}

run_eng off     --rtl-islands=off
run_eng islands --sv-engine=islands
run_eng fast    --sv-engine=fast
run_eng auto    --sv-engine=auto

diff -u off.txt islands.txt
diff -u off.txt fast.txt
diff -u off.txt auto.txt
grep -q '^DONE$' off.txt

# Verify derived clocks actually merged under --sv-engine=fast
NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r top >rt.log 2>&1
grep -q 'dclk=[1-9]' rt.log

# Force/release on a derived clock net must disqualify cleanly and match off
cat >dclk_force.sv <<'EOF2'
`timescale 1ns/1ps

module dclk_cell #(parameter [0:0] INV_CLK = 1'b1) (
  input  wire clk,
  input  wire d,
  output reg  q = 1'b0
);
  wire pclk = clk ^ INV_CLK;
  always @(posedge pclk) q <= d;
endmodule

module top_force;
  reg clk = 1'b0, d = 1'b0;
  wire q;
  dclk_cell #(.INV_CLK(1'b1)) u0 (.clk(clk), .d(d), .q(q));

  initial begin
    #5 d = 1'b1; clk = 1'b1;
    #5 clk = 1'b0; // posedge pclk -> q=1
    #2 $display("A q=%b", q);
    force u0.pclk = 1'b0;
    #3 d = 1'b0; clk = 1'b1;
    #5 clk = 1'b0; // pclk forced 0 -> q stays 1
    #2 $display("B q=%b", q);
    force u0.pclk = 1'b1; // forced posedge -> q=0
    #2 $display("C q=%b", q);
    release u0.pclk;
    #3 d = 1'b1; clk = 1'b1;
    #5 clk = 1'b0; // posedge pclk after release -> q=1
    #2 $display("D q=%b", q);
    $finish;
  end
endmodule
EOF2

nvc --work=wf_off  -a dclk_force.sv -e --rtl-islands=off top_force
nvc --work=wf_fast -a dclk_force.sv -e --sv-engine=fast top_force
nvc --work=wf_off  -r top_force | grep -E '^[ABCD] ' > f_off.txt
nvc --work=wf_fast -r top_force | grep -E '^[ABCD] ' > f_fast.txt
diff -u f_off.txt f_fast.txt
grep -q '^D q=1$' f_off.txt
