module cli_fast_compile1_dut(
  input  logic        clk,
  input  logic        rst,
  input  logic [15:0] a,
  output logic [15:0] acc
);
  always_ff @(posedge clk) begin
    if (rst)
      acc <= 16'd0;
    else
      acc <= acc + a;
  end
endmodule

module cli_fast_compile1;
  logic        clk = 0, rst = 1;
  logic [15:0] a = 16'd3, acc;
  cli_fast_compile1_dut dut(clk, rst, a, acc);
  always #5 clk = ~clk;

  integer i;
  initial begin
    @(posedge clk); #1;
    rst = 0;
    for (i = 0; i < 16; i = i + 1) begin
      a = i[15:0] + 16'd1;
      @(posedge clk); #1;
    end
    $display("ACC %h", acc);
    $finish;
  end
endmodule
