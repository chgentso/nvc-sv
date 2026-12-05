// Clock bits through slice links (svsim_build_slclk): one-bit clock ports
// of instances connected to bits of a wider net that only their edge
// groups look at keep no store and are not marked; the push-down of the
// parent tests their edges.  A force and a release of such a bit give it
// its store back (svsim_slclk_off); a process that starts to wait on one
// in the middle of the run and a hierarchical read of one do not (the
// kernel reads the bits of the signal, which the parent keeps current).
// Parents written by a cone (a replicated clock, as a clock gate fanned
// out to many instances) and by the kernel (blocking writes of a process,
// deferred while flip-flops sample: svsim_defer_slink_edges), 4-state
// values with x and z, 2-state children, posedge, negedge and any-edge
// groups.

module svsim_slclk1_pos(input wire clk, input logic [3:0] d,
                        output logic [3:0] q = 0);
   always @(posedge clk) q <= d;
endmodule

module svsim_slclk1_neg(input wire clk, input logic [3:0] d,
                        output logic [3:0] q = 0);
   always @(negedge clk) q <= q + d;
endmodule

module svsim_slclk1_any(input wire clk, input logic [3:0] d,
                        output logic [3:0] q = 0);
   always @(edge clk) q <= q ^ d;
endmodule

module svsim_slclk1_two(input bit clk, input bit [3:0] d,
                        output bit [3:0] q);
   always @(posedge clk) q <= q + d;
endmodule

module svsim_slclk1;
   logic       clk = 0;
   logic [3:0] g = 0;          // Clock enables
   logic [3:0] d = 4'h1;
   logic [7:0] kb = 0;         // Written by the process below
   wire  [15:0] kc;            // Written by cones: {4{g[i] & clk}}
   wire  [3:0] kf, kw, kr;     // Forced, waited on, read
   wire  [3:0] qp[4], qn[4], qa[4], qt[4], qk[4], qf[4], qw[4], qr[4];

   for (genvar i = 0; i < 4; i++) begin : gk
      assign kc[i*4 +: 4] = {4{g[i] & clk}};
   end
   assign kf = {4{g[0] | clk}};
   assign kw = {4{g[1] ^ clk}};
   assign kr = {4{g[3] & ~clk}};

   for (genvar i = 0; i < 4; i++) begin : u
      svsim_slclk1_pos p(.clk(kc[i*4]),     .d(d),          .q(qp[i]));
      svsim_slclk1_neg n(.clk(kc[i*4 + 1]), .d(d ^ i[3:0]), .q(qn[i]));
      svsim_slclk1_any a(.clk(kc[i*4 + 2]), .d(d + i[3:0]), .q(qa[i]));
      svsim_slclk1_two t(.clk(kc[i*4 + 3]), .d(d),          .q(qt[i]));
      svsim_slclk1_pos k(.clk(kb[i]),       .d(kb[7:4]),    .q(qk[i]));
      svsim_slclk1_neg f(.clk(kf[i]),       .d(d),          .q(qf[i]));
      svsim_slclk1_pos w(.clk(kw[i]),       .d(d + 4'd2),   .q(qw[i]));
      svsim_slclk1_pos r(.clk(kr[i]),       .d(~d),         .q(qr[i]));
   end

   always #5 clk = ~clk;

   // Process-written clocks change with the flip-flops' clock edge, and
   // the upper bits feed flip-flop data
   always @(posedge clk) kb = {kb[6:4], ~kb[7], kb[2:0], ~kb[3]};

   integer i;
   initial begin
      for (i = 0; i < 48; i = i + 1) begin
         @(negedge clk);
         #1 d = d * 4'd3 + 4'd1;
         g = g + 4'd5;
         if (i == 9)
            g[1] = 1'bx;
         if (i == 13)
            g[2] = 1'bz;
         $display("%0t g=%b kb=%h p=%h%h%h%h n=%h%h%h%h a=%h%h%h%h t=%h%h%h%h",
                  $time, g, kb, qp[0], qp[1], qp[2], qp[3],
                  qn[0], qn[1], qn[2], qn[3], qa[0], qa[1], qa[2], qa[3],
                  qt[0], qt[1], qt[2], qt[3]);
         $display("%0t k=%h%h%h%h f=%h%h%h%h w=%h%h%h%h r=%h%h%h%h",
                  $time, qk[0], qk[1], qk[2], qk[3], qf[0], qf[1], qf[2],
                  qf[3], qw[0], qw[1], qw[2], qw[3], qr[0], qr[1], qr[2],
                  qr[3]);
         if (i == 16)
            force u[1].f.clk = 1'b1;
         if (i == 20)
            release u[1].f.clk;
         if (i == 24)
            #2 force u[3].f.clk = 1'b0;
         if (i == 27)
            #3 release u[3].f.clk;
         if (i == 30)
            $display("read r.clk=%b%b%b%b", u[0].r.clk, u[1].r.clk,
                     u[2].r.clk, u[3].r.clk);
      end
      $finish;
   end

   // Waits on a clock bit from the middle of the run on
   initial begin
      #203;
      repeat (6) begin
         @(posedge u[2].w.clk);
         $display("%0t posedge u2.w.clk", $time);
      end
   end
endmodule
