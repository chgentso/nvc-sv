// A cell whose output vector is driven by an array of buffer instances
module nl_buf8 (output [7:0] Q, input C, input [7:0] D);
  reg [7:0] r = 8'h00;
  always @(posedge C) r <= D;
  buf b[7:0] (Q, r);
endmodule

module vlog_nl_gatearr;
  reg clk = 0;
  reg [7:0] d = 0;
  wire [7:0] q0, q1;
  integer i;

  always #5 clk = ~clk;

  nl_buf8 u0 (.Q(q0), .C(clk), .D(d));
  nl_buf8 u1 (.Q(q1), .C(clk), .D(~d));

  initial begin
    for (i = 0; i < 6; i = i + 1) begin
      d = i * 37 + 5;
      @(posedge clk);
      #1 $display("%0d: q0=%h q1=%h", i, q0, q1);
    end
    $finish;
  end
endmodule
