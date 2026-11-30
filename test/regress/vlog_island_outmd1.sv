// The continuous assignment of a child to its output port is a driver of
// the net the port is connected to, resolved with the other drivers of
// that net (a stronger one wins, equal ones of different value give x)

module vlog_island_outmd1;
  logic [3:0] a;
  wire [3:0] ys, ye;
  mid #(.STRONG(1)) ms(.sig(a), .y(ys));
  mid #(.STRONG(0)) me(.sig(a), .y(ye));
  initial begin
    a = 0;
    repeat (3) begin
      #1 $display("%0t a=%h ys=%h ye=%h", $time, a, ys, ye);
      a = a + 3;
    end
    $finish;
  end
endmodule

module mid #(parameter STRONG = 1) (input [3:0] sig, output [3:0] y);
  wire [3:0] w;
  drv d(.o(w));
  if (STRONG) begin : g
    assign (supply1, supply0) w = sig;
  end
  else begin : g
    assign w = sig;
  end
  assign y = w + 1;
endmodule

module drv(output [3:0] o);
  assign o = 4'h5;
endmodule
