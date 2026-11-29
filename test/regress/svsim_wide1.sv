// A register file held as one 1024-bit vector in --sv-engine=fast: the
// part-select assignments of the clocked and combinational processes
// compare and store only the part, the reads load nothing but the part
// they need and the commit compares whole vectors; the output equals that
// of --rtl-islands=off

module svsim_wide1;
   logic          clk = 0;
   logic          we;
   logic [4:0]    wa, ra;
   logic [31:0]   wd;
   logic [1023:0] rf;
   logic [1023:0] cmb;
   logic [63:0]   pair;
   logic [31:0]   rd;
   logic [255:0]  slice;
   logic [63:0]   lfsr = 64'hdead_beef_cafe_f00d;
   logic          same;

   logic          rst = 1;

   always_ff @(posedge clk)
      if (rst) rf <= {32{32'hffff_ffff}};
      else if (we) rf[wa * 32 +: 32] <= wd;

   always_comb rd = rf[ra * 32 +: 32];

   always_comb begin
      cmb = '0;
      cmb[wa * 32 +: 32] = wd;
   end

   always_comb begin
      pair = ra < 31 ? rf[ra * 32 +: 64] : '0;
      slice = rf[1023 -: 256];
      same = (cmb[wa * 32 +: 32] === wd);
   end

   function automatic logic [63:0] next;
      lfsr = lfsr ^ (lfsr << 13);
      lfsr = lfsr ^ (lfsr >> 7);
      lfsr = lfsr ^ (lfsr << 17);
      return lfsr;
   endfunction

   initial begin
      we = 0; wa = 0; ra = 0; wd = 0;
      #1 clk = 1;
      #1 clk = 0;
      rst = 0;
      for (int i = 0; i < 120; i++) begin
         logic [63:0] r;
         r = next();
         wa = r[4:0];
         ra = r[12:8];
         wd = r[63:32];
         if (i % 9 == 4)
            wd[r[20:16]] = 1'bx;
         we = r[24] | (i % 3 == 0);
         #1 clk = 1;
         #1 clk = 0;
         #1 $display("%0d wa=%0d ra=%0d we=%b wd=%h rd=%h same=%b pair=%h cmb=%h", i,
                     wa, ra, we, wd, rd, same, pair, cmb[wa * 32 +: 32]);
         if (i % 20 == 19)
            $display("rf=%h slice=%h", rf, slice);
      end
      $finish;
   end
endmodule
