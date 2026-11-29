// A 600-bit vector with whole-vector and part-select updates in
// the island engine: the commits and the stores compare it against the
// state in place, so a part rewritten with its own value and a vector
// copied unchanged must leave the readers as they were; the output equals
// that of --rtl-islands=off

module vlog_island_wide2;
   logic         clk = 0, rst = 1;
   logic [3:0]   sel;
   logic [19:0]  val;
   logic [599:0] vec, nxt, cmb, pre;
   logic [19:0]  got, pgot;
   logic         eq, ne;
   logic [63:0]  lfsr = 64'h0123_4567_89ab_cdef;

   always_ff @(posedge clk)
      if (rst) begin
         vec <= '0;
         nxt <= '0;
      end
      else begin
         nxt <= vec;
         vec[sel * 20 +: 20] <= val;
      end

   always_comb begin
      cmb = vec;
      cmb[(sel ^ 4'd1) * 20 +: 20] = val;
   end

   always_comb begin
      pre = nxt;
      pre[sel * 20 +: 20] = pre[sel * 20 +: 20];
   end

   always_comb begin
      got = vec[sel * 20 +: 20];
      pgot = pre[sel * 20 +: 20];
      eq = vec === nxt;
      ne = cmb !== vec;
   end

   function automatic logic [63:0] next;
      lfsr = lfsr ^ (lfsr << 13);
      lfsr = lfsr ^ (lfsr >> 7);
      lfsr = lfsr ^ (lfsr << 17);
      return lfsr;
   endfunction

   initial begin
      sel = 0;
      val = 0;
      #1 clk = 1;
      #1 clk = 0;
      rst = 0;
      for (int i = 0; i < 150; i++) begin
         logic [63:0] r;
         r = next();
         sel = r[3:0] % 10;
         // Often the value already held
         val = r[8] ? vec[sel * 20 +: 20] : r[39:20];
         if (i % 11 == 3)
            val[r[44:40] % 20] = 1'bx;
         #1 clk = 1;
         #1 clk = 0;
         #1 $display("%0d sel=%0d val=%h got=%h pgot=%h eq=%b ne=%b", i, sel,
                     val, got, pgot, eq, ne);
         if (i % 25 == 24)
            $display("vec=%h nxt=%h cmb=%h", vec, nxt, cmb);
      end
      $finish;
   end
endmodule
