set -xe

# V_NET_DECL initializer continuous assignments (wire x = expr;) are absorbed
# into svsim/islands, including === 1'bz pull normalization and ternary mux
# chains, while delayed and multi-driver net declarations stay in the kernel.

unset NVC_SV_ENGINE NVC_ISLAND_FAST
export NVC_RTL_ISLANDS=hier

cat >netdecl1.sv <<'EOF2'
`timescale 1ns/1ps

module lc_cell #(
  parameter [3:0] LUT = 4'b0110,
  parameter [0:0] INV_CLK = 1'b0
) (
  input  wire i0,
  input  wire i1,
  input  wire clk,
  input  wire cen,
  input  wire sr,
  output wire lo,
  output wire o
);
  wire i0_pd  = (i0  === 1'bz) ? 1'b0 : i0;
  wire i1_pd  = (i1  === 1'bz) ? 1'b0 : i1;
  wire sr_pd  = (sr  === 1'bz) ? 1'b0 : sr;
  wire cen_pu = (cen === 1'bz) ? 1'b1 : cen;

  wire [1:0] lut_s1 = i1_pd ? LUT[3:2] : LUT[1:0];
  wire lut_o = i0_pd ? lut_s1[1] : lut_s1[0];
  wire pclk = clk ^ INV_CLK;

  reg q = 1'b0;
  always @(posedge pclk) begin
    if (cen_pu)
      q <= sr_pd ? 1'b0 : lut_o;
  end

  assign lo = lut_o;
  assign o  = q;
endmodule

module kernel_cases(
  input  wire a,
  input  wire b,
  output wire dly_out,
  output wire md_out
);
  // Explicit delay on V_NET_DECL must stay in kernel
  wire #3 dly_net = a ^ b;
  // Multi-driver target must stay in kernel
  wire md_net = a;
  assign md_net = b;

  assign dly_out = dly_net;
  assign md_out  = md_net;
endmodule

module top;
  reg clk = 0;
  reg a = 0, b = 0, sr = 0;
  wire lo0, o0, lo1, o1, dly_out, md_out;

  // Connected cell
  lc_cell #(.LUT(4'b1001), .INV_CLK(1'b0)) u0 (
    .i0(a), .i1(b), .clk(clk), .cen(1'b1), .sr(sr), .lo(lo0), .o(o0)
  );
  // Cell with unconnected i1/cen/sr (testing === 1'bz pull normalization)
  lc_cell #(.LUT(4'b0110), .INV_CLK(1'b1)) u1 (
    .i0(a), .clk(clk), .lo(lo1), .o(o1)
  );
  // Delayed and multi-driver V_NET_DECL cases
  kernel_cases uk (.a(a), .b(b), .dly_out(dly_out), .md_out(md_out));

  always #5 clk = ~clk;

  initial begin
    #2  a = 1'b0; b = 1'b0; sr = 1'b1;
    #10 sr = 1'b0; a = 1'b1; b = 1'b0;
    #10 a = 1'b0; b = 1'b1;
    #10 a = 1'b1; b = 1'b1;
    #10 a = 1'bz; b = 1'b0;
    #10 a = 1'b0; b = 1'bz;
    #10 a = 1'b1; b = 1'b0;
    #10 $display("DONE lo0=%b o0=%b lo1=%b o1=%b dly=%b md=%b",
                 lo0, o0, lo1, o1, dly_out, md_out);
    $finish;
  end

  always @(lo0 or o0 or lo1 or o1 or dly_out or md_out)
    $display("t=%0t lo0=%b o0=%b lo1=%b o1=%b dly=%b md=%b",
             $time, lo0, o0, lo1, o1, dly_out, md_out);
endmodule
EOF2

run_eng() {
  local tag=$1; shift
  nvc --work=w_$tag -a netdecl1.sv -e "$@" top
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
grep -q '^DONE ' off.txt

# Verify lc_cell has zero kernel process executions under --sv-engine=fast
NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r top >rt.log 2>&1
! grep -q 'LC_CELL' rt.log
