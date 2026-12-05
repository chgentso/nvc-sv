// Census of reduced visibility and whole-design optimisation
// (NVC_SVSIM_CENSUS): dead logic, a constant tie-off and a chain across
// instances in a small design

module svsim_census1_leaf(input logic a, input logic b, input logic tie,
                          output logic y, output logic unused);
   assign y = a & b & tie;
   assign unused = a ^ b;         // Nothing reads this output
endmodule

module svsim_census1_mid(input logic [3:0] x, output logic [3:0] z);
   logic w, w2;
   logic [1:0] v;
   wire one = 1'b1;
   svsim_census1_leaf u0(.a(x[0]), .b(x[1]), .tie(one), .y(w), .unused());
   // v reaches the leaf only through bit selects of a port actual: its
   // writer is live
   assign v = x[3:2] ^ x[1:0];
   svsim_census1_leaf u1(.a(v[0]), .b(v[1]), .tie(one), .y(w2), .unused());
   assign z = {2'b0, w2, w} | {x[3:2], 2'b00};
endmodule

module svsim_census1;
   logic       clk = 0;
   logic [3:0] x = 0;
   logic [3:0] z;
   logic [3:0] q;

   svsim_census1_mid m0(.x(x), .z(z));

   always #5 clk = ~clk;

   always_ff @(posedge clk)
     q <= z;

   initial begin
      repeat (6) begin
         @(negedge clk);
         x = x + 3;
         @(posedge clk);
         #1 $display("x=%0d q=%0d", x, q);
      end
      $finish;
   end
endmodule
