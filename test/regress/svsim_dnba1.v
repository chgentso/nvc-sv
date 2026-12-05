// Non-blocking assignments with a constant intra-assignment delay run in
// svsim: each delayed update is made in the non-blocking region of the
// time step its delay ends in, in the order the updates were made, also
// when a later one is made before an earlier one has landed.  The output
// equals --rtl-islands=off.
`timescale 1ns/1ps

// A 64x1 RAM with three read ports and one read/write port, written on
// the falling edge, with a write enable that treats z as 1
module svsim_dnba1_ram #(parameter [63:0] INIT_A = 64'h0, INIT_B = 64'h0,
                         INIT_C = 64'h0, INIT_D = 64'h0)
  (output OA, OB, OC, OD, input [5:0] AA, AB, AC, AD,
   input DA, DB, DC, DD, input WCLK, WE);
  reg [63:0] mem_a = INIT_A, mem_b = INIT_B, mem_c = INIT_C, mem_d = INIT_D;
  wire we_in = (WE === 1'bz) || WE;
  always @(negedge WCLK)
    if (we_in) begin
      mem_a[AD] <= #0.1 DA;
      mem_b[AD] <= #0.1 DB;
      mem_c[AD] <= #0.1 DC;
      mem_d[AD] <= #0.1 DD;
    end
  assign OA = mem_a[AA];
  assign OB = mem_b[AB];
  assign OC = mem_c[AC];
  assign OD = mem_d[AD];
endmodule

// A shift register whose delay is longer than the clock period, writes of
// a constant part, of one bit of a part and of one bit of a wide vector
module svsim_dnba1_srl (input clk, en, d, input [1:0] sel,
                        output [7:0] q, output [3:0] p);
  reg [7:0] sr = 8'h5a;
  reg [3:0] pr = 4'b0;
  reg [127:0] wide = 0;
  assign q = sr;
  assign p = pr ^ {wide[127], wide[64], wide[63], wide[0]};
  always @(posedge clk)
    if (en) begin
      sr <= #12 {sr[6:0], d};    // Lands after the next edge
      pr[2:1] <= #3 sel;
      pr[1] <= #3 ~d;            // Same bit, same time: this one wins
      pr[3] <= #0.5 d ^ sel[0];
      wide[{sel, sel, sel, 1'b1}] <= #2 d;
      wide[{sel[0], 6'd0}] <= #2 ~d;
    end
endmodule

module svsim_dnba1;
  reg clk = 0, we = 1'bz, en = 0, d = 0;
  reg [5:0] aa = 0, ab = 1, ac = 2, ad = 0;
  reg da = 0, db = 0, dc = 0, dd = 0;
  reg [1:0] sel = 0;
  wire oa, ob, oc, od;
  wire [7:0] q;
  wire [3:0] p;

  svsim_dnba1_ram #(.INIT_A(64'h0123_4567_89ab_cdef),
                    .INIT_B(64'hffff_0000_ffff_0000),
                    .INIT_C(64'h8000_0000_0000_0001))
    u_ram (oa, ob, oc, od, aa, ab, ac, ad, da, db, dc, dd, clk, we);

  svsim_dnba1_srl u_srl (clk, en, d, sel, q, p);

  always #5 clk = ~clk;

  initial
    $monitor("%t oa=%b ob=%b oc=%b od=%b q=%h p=%b", $realtime, oa, ob,
             oc, od, q, p);

  integer i;
  initial begin
    for (i = 0; i < 60; i = i + 1) begin
      @(posedge clk);    // The RAM writes on the falling edge
      #1;
      aa = $random;
      ab = $random;
      ac = ad;
      ad = $random;
      {da, db, dc, dd} = $random;
      if (i % 11 == 3)
        ad = 6'bxx0101;  // Unknown write address: no update
      if (i % 13 == 5)
        da = 1'bx;
      if (i % 17 == 7)
        we = 1'bx;
      else if (i % 5 == 0)
        we = 1'bz;       // Writes
      else
        we = $random;
      en = $random;
      d = $random;
      sel = $random;
    end
    $finish;
  end
endmodule
