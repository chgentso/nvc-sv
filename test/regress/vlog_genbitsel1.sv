// Constant selects with a genvar index in the generate blocks of an RTL
// island: an index of a parameter with several packed dimensions picks an
// element, and an index counts from the declared range of the parameter

module perm #(parameter logic [3:0][1:0] P = '0,
              parameter logic [5:2] EN = '0,
              parameter logic [0:3] UP = '0)
   (input logic clk, input logic [3:0] d,
    output logic [3:0] o, output logic [5:2] e, output logic [3:0] u);
   logic [3:0] q;
   always_ff @(posedge clk) q <= d;
   for (genvar k = 0; k < 4; k++) begin : g_perm
      assign o[k] = q[P[k]];
      assign u[k] = q[UP[k] ? 3 : 0];
   end
   for (genvar k = 2; k < 6; k++) begin : g_en
      assign e[k] = q[EN[k] ? k - 2 : 3];
   end
endmodule

module vlog_genbitsel1;
   logic clk = 0;
   logic [3:0] d, o, u;
   logic [5:2] e;
   int errors = 0;

   // P[k] = 3 - k reverses the bits; EN[2] and EN[3] are set; UP[0] is
   // the most significant bit
   perm #(.P({2'd0, 2'd1, 2'd2, 2'd3}), .EN(4'b0011), .UP(4'b1000))
      u_perm (.clk, .d, .o, .e, .u);

   task check(input logic [3:0] din, input logic [3:0] exp_o,
              input logic [5:2] exp_e, input logic [3:0] exp_u);
      d = din;
      #1 clk = 1;
      #1 clk = 0;
      if (o !== exp_o || e !== exp_e || u !== exp_u) begin
         $display("FAILED d=%b o=%b/%b e=%b/%b u=%b/%b", din, o, exp_o,
                  e, exp_e, u, exp_u);
         errors++;
      end
   endtask

   initial begin
      // o = reversed d, e = {d[3], d[3], d[1], d[0]}, u = {d[0] x3, d[3]}
      check(4'b0001, 4'b1000, 4'b0001, 4'b1110);
      check(4'b1010, 4'b0101, 4'b1110, 4'b0001);
      check(4'b0110, 4'b0110, 4'b0010, 4'b0000);
      if (errors == 0)
         $display("PASSED");
   end
endmodule
