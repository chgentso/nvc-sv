module svcore_cold3_dut(input logic clk, input logic rst, input logic [7:0] d,
                        output logic [7:0] q, output logic [7:0] y);
  logic [7:0] r1, r2;
  always_ff @(posedge clk) begin
    if (rst) begin
      r1 <= 8'h00;
      r2 <= 8'h00;
    end
    else begin
      r1 <= d + 8'd3;
      r2 <= r1 ^ {d[3:0], d[7:4]};
    end
  end
  assign q = r2;
  assign y = (r1 & 8'h5a) | (r2 >> 1);
endmodule

module svcore_cold3;
  logic clk = 0, rst = 1;
  logic [7:0] d = 8'h11, q, y;
  int n;
  svcore_cold3_dut u(.*);
  initial begin
    if (!$value$plusargs("n=%d", n))
      n = 3;
    repeat (n) begin
      #5 clk = 1;
      #5 clk = 0;
      rst = 0;
      d = d + 8'h23;
    end
    $display("q=%h y=%h", q, y);
    $finish;
  end
endmodule
