// An unbased unsized literal such as '1 connected to an input port fills
// the whole port (IEEE 1800-2017 5.7.1), also when the port is a net the
// fast engine links to the constant

module leaf (input logic clk, input [7:0] ones, input [7:0] zeros,
             input [7:0] xs, input [3:0] narrow, output logic [7:0] q1,
             output logic [7:0] q0, output logic [7:0] qx,
             output logic [3:0] qn);
   always_ff @(posedge clk) begin
      q1 <= ones;
      q0 <= zeros;
      qx <= xs;
      qn <= narrow;
   end
endmodule

module mid (input logic clk, output logic [7:0] q1, output logic [7:0] q0,
            output logic [7:0] qx, output logic [3:0] qn);
   leaf u (.clk, .ones('1), .zeros('0), .xs('x), .narrow(2'b11), .q1, .q0,
           .qx, .qn);
endmodule

module vlog_fillport1;
   logic clk = 0;
   logic [7:0] q1, q0, qx;
   logic [3:0] qn;

   mid m (.clk, .q1, .q0, .qx, .qn);

   initial begin
      #1 clk = 1;
      #1 clk = 0;
      if (q1 === 8'hff && q0 === 8'h00 && qx === 8'hxx && qn === 4'b0011)
         $display("PASSED");
      else
         $display("FAILED q1=%b q0=%b qx=%b qn=%b", q1, q0, qx, qn);
   end
endmodule
