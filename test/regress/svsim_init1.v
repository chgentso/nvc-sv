// Initial blocks that only set variables to constants run in svsim as
// cones at time zero when nothing else writes the variables except
// non-blocking assignments with a delay: the netlist-shaped RAM cell of
// nlcells and a shift register.  Initial blocks that do more, or set a
// variable another process also writes, stay in the kernel.  The output
// equals --rtl-islands=off.
`include "nlcells/cells.vh"

module svsim_init1_srl #(parameter [7:0] SEED = 8'h5a)
  (input clk, en, d, output [7:0] q, output [3:0] p);
  reg [7:0] sr;
  reg [3:0] pr;
  initial begin
    sr = SEED ^ 8'hff;
    pr = 4'b1x0z;
  end
  assign q = sr;
  assign p = pr;
  always @(posedge clk)
    if (en) begin
      sr <= #3 {sr[6:0], d};
      pr <= #1 {pr[2:0], ^sr};
    end
endmodule

// Stays in the kernel: the initial block has a delay, and the other
// variable has a flip-flop writer without a delay
module svsim_init1_kern (input clk, d, output reg [3:0] a, output [3:0] b);
  reg [3:0] r;
  initial begin
    a = 4'h3;
    #7 a = 4'h9;
  end
  initial r = 4'ha;
  always @(posedge clk) r <= {r[2:0], d};
  assign b = r;
endmodule

module svsim_init1;
  reg clk = 0, we = 1'bz, en = 0, d = 0;
  reg [5:0] aa = 0, ab = 1, ac = 2, ad = 0;
  reg da = 0, db = 0, dc = 0, dd = 0;
  wire oa, ob, oc, od;
  wire [7:0] q;
  wire [3:0] p, ka, kb;

  nl_ram64q #(.INIT_A(64'h0123_4567_89ab_cdef),
              .INIT_B(64'hffff_0000_ffff_0000),
              .INIT_C(64'h8000_0000_0000_0001),
              .IS_WCLK_INV(1'b1))
    u_ram (oa, ob, oc, od, aa, ab, ac, ad, da, db, dc, dd, clk, we);

  svsim_init1_srl #(8'h3c) u_srl (clk, en, d, q, p);
  svsim_init1_kern u_kern (clk, d, ka, kb);

  always #5 clk = ~clk;

  initial
    $monitor("%t oa=%b ob=%b oc=%b od=%b q=%h p=%b ka=%h kb=%h", $realtime,
             oa, ob, oc, od, q, p, ka, kb);

  integer i;
  initial begin
    for (i = 0; i < 40; i = i + 1) begin
      @(posedge clk);
      #1;
      aa = $random;
      ab = $random;
      ac = ad;
      ad = $random;
      {da, db, dc, dd} = $random;
      we = (i % 5 == 0) ? 1'bz : $random;
      en = $random;
      d = $random;
    end
    $finish;
  end
endmodule
