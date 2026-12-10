// A hierarchical force and release of an instance-internal net that
// is read by one cone only, in a chain svsim merges into one cone: the
// reader must run after the force and after the release
module m(input logic [7:0] d, output logic [7:0] y);
  logic [7:0] a1, a3;
  assign a1 = d + 8'd1;
  assign a3 = a1 * 8'd3;
  assign y = a3 - d;
endmodule
module svsim_force3;
  logic [7:0] d = 8'h10;
  wire [7:0] y;
  m u(d, y);
  initial begin
    #5 $display("%0t y=%h", $time, y);
    force u.a3 = 8'hbe;
    #1 $display("%0t y=%h", $time, y);
    #5 d = 8'h20;
    #1 $display("%0t y=%h", $time, y);
    release u.a3;
    #1 $display("%0t y=%h", $time, y);
    #1 $finish;
  end
endmodule
