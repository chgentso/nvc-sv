// A two-state output port collapsed into a four-state net of the parent:
// the net takes the known values the child stores (its unknown bits stay
// zero), and an edge of it wakes the parent

module svsim_port2s1;
  wire r;
  wire y;
  logic c = 0;
  int n = 0;

  sub s(.c(c), .o(r));
  assign y = ~r;

  always @(negedge r) n++;

  initial begin
    #1 $display("%0t r=%b y=%b n=%0d", $time, r, y, n);
    c = 1;
    #1 $display("%0t r=%b y=%b n=%0d", $time, r, y, n);
    $finish;
  end
endmodule

module sub(input logic c, output bit o);
  assign o = ~c;
endmodule
