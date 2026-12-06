`timescale 1ns/1ns

// Random sequences of puts, forces and releases from VPI
// (test/vpi/vpi_putrand1.c) on bits of nets that continuous assignments
// write in slices, on variables, on flip-flops, on variables that
// always_comb and always @* blocks write and on a variable that a
// continuous assignment writes.  The counters show every edge of each bit
// of the nets and of the combinational variables.  Every engine gives the
// output of --rtl-islands=off.

module vpi_putrand1_cnt(input wire clk, output logic [3:0] p = 0, n = 0);
   always @(posedge clk) p <= p + 1;
   always @(negedge clk) n <= n + 1;
endmodule

// The same after time zero: a combinational variable's first value is
// not compared here
module vpi_putrand1_cnt1(input wire clk, output logic [3:0] p = 0, n = 0);
   always @(posedge clk) if ($time > 0) p <= p + 1;
   always @(negedge clk) if ($time > 0) n <= n + 1;
endmodule

module vpi_putrand1;
   logic       clk = 0;
   logic [1:0] g = 2'b11;
   wire  [3:0] kc;         // Two slices of two bits, one assignment each
   wire  [1:0] kd;         // One bit per assignment
   wire  [3:0] kr;         // All of it from one assignment
   logic [3:0] r = 0;      // Flip-flops
   logic [3:0] ac;         // always_comb
   logic [1:0] aa;         // always @*
   logic [1:0] cv;         // Continuous assignment
   wire  [3:0] pc[4], nc[4];
   wire  [3:0] pd[2], nd[2];
   wire  [3:0] pr[4], nr[4];
   wire  [3:0] pa[4], na[4];
   wire  [3:0] pb[2], nb[2];

   for (genvar i = 0; i < 2; i++) begin : gk
      assign kc[i*2 +: 2] = {2{g[i] & clk}};
      assign kd[i] = g[i] ^ clk;
   end

   assign kr = r ^ {g, g};

   for (genvar i = 0; i < 4; i++) begin : c
      vpi_putrand1_cnt u(.clk(kc[i]), .p(pc[i]), .n(nc[i]));
   end

   for (genvar i = 0; i < 2; i++) begin : d
      vpi_putrand1_cnt u(.clk(kd[i]), .p(pd[i]), .n(nd[i]));
   end

   for (genvar i = 0; i < 4; i++) begin : e
      vpi_putrand1_cnt u(.clk(kr[i]), .p(pr[i]), .n(nr[i]));
   end

   for (genvar i = 0; i < 4; i++) begin : f
      vpi_putrand1_cnt1 u(.clk(ac[i]), .p(pa[i]), .n(na[i]));
   end

   for (genvar i = 0; i < 2; i++) begin : h
      vpi_putrand1_cnt1 u(.clk(aa[i]), .p(pb[i]), .n(nb[i]));
   end

   always_comb ac = {r[1:0], r[3:2] ^ g};

   always @* aa = g & {2{clk}};

   assign cv = {g[1] & clk, g[0]};

   always @(posedge clk) r <= {r[2:0], r[3] ^ g[0]};

   always #5 clk = ~clk;

   initial #200 $finish;
endmodule
