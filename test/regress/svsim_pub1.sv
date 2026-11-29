// Publication of svsim nets to readers the module descriptors do not see:
// a net of the parent connected to a child by an implicit .* port
// connection, and a variable of the child that the parent reads through a
// hierarchical name (its kernel process waits on the signal before the
// engine is set up).  Compared with --rtl-islands=off.

module p_child(input logic [7:0] d, output logic [7:0] y);
  logic [7:0] c;
  always_comb c = d + 8'd5;
  assign y = c ^ 8'h0f;
endmodule

module svsim_pub1;
  logic [7:0] base = 8'd1;
  wire [7:0] d, y;

  assign d = base * 8'd3;               // A cone of this body
  p_child u(.*);

  always @(u.c) $display("%0t c=%h", $time, u.c);
  // A wait that starts after time zero (y has a zero-width glitch at time
  // zero without the engine)
  initial #1 forever @(y) $display("%0t y=%h", $time, y);
  initial begin
    repeat (6) #10 base = base + 8'd7;
    #1 $finish;
  end
endmodule
