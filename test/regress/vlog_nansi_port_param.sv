module sub (i, o);
  parameter N = 3;
  localparam M = N - 1;
  input [N : 0] i;   // Conflicts with the wire for the default N
  output [M : 0] o;
  wire [2:0] i;
  wire [1:0] o;
  assign o = i[1:0];
endmodule

module vlog_nansi_port_param;
  wire [2:0] i = 3'b101;
  wire [1:0] o;
  sub #(.N(2)) s (i, o);

  initial begin
    #1;
    if (o !== 2'b01) $fatal(1, "o=%b", o);
    $display("PASSED");
  end
endmodule
