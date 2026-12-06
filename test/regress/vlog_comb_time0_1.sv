// always_comb runs once at time zero after every initial and always
// procedure has started (IEEE 1800-2017 9.2.2.2), so its first write is an
// event for the procedures that wait for it wherever they are in the
// source text

module cnt(input wire clk, output logic [3:0] p = 0, n = 0);
   always @(posedge clk) p <= p + 1;
   always @(negedge clk) n <= n + 1;
endmodule

module vlog_comb_time0_1;
   logic [1:0] g = 2'b01;
   logic [1:0] ac;
   wire [3:0] p0, n0, p1, n1;
   always_comb ac = g;                       // before the watchers
   cnt u0(.clk(ac[0]), .p(p0), .n(n0));      // x -> 1: posedge
   cnt u1(.clk(ac[1]), .p(p1), .n(n1));      // x -> 0: negedge

   logic [1:0] v;
   int nany = 0, npos = 0, nneg = 0;
   always_comb v = g;
   always @(v) nany++;
   always @(posedge v[0]) npos++;
   always @(negedge v[1]) nneg++;

   logic [1:0] w;                            // a chain of two blocks
   int nw = 0;
   always @(w) nw++;
   logic [1:0] m;
   always_comb w = m;
   always_comb m = g;

   initial #1 begin
      $display("ac=%b p0=%0d n0=%0d p1=%0d n1=%0d", ac, p0, n0, p1, n1);
      $display("v=%b nany=%0d npos=%0d nneg=%0d", v, nany, npos, nneg);
      $display("w=%b nw=%0d", w, nw);
   end
endmodule
