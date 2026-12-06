`timescale 1ns/1ns
module fz_tb;
  logic clk;
  logic rst = 1'b0;
  logic [0:0] in0;
  logic [0:0] in1;
  wire out0;
  wire out1;
  wire out2;
  wire out3;
  m0 dut (
    .clk(clk),
    .rst(rst),
    .in0(in0),
    .in1(in1),
    .out0(out0),
    .out1(out1),
    .out2(out2),
    .out3(out3));
  fz_gsr fz_gsr();
`ifdef FZ_DUMPVARS
  initial begin
    if ($test$plusargs("fzvcd")) begin
      $dumpfile("fz.vcd");
      $dumpvars(0, fz_tb);
    end
  end
`endif
  initial begin #1 clk = 1'b0; #9 clk = 1'b1; forever #10 clk = ~clk; end
  initial begin #3 rst = 1'b1; #60 rst = 1'b0; end
  initial begin
    #2 in0 = 1'b1;
    @(negedge clk) in0 <= 1'bx;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'bz;
    @(negedge clk) in0 <= 1'bz;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'bz;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'bx;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b1;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
    @(negedge clk) in0 <= 1'b0;
  end
  initial begin
    #2 in1 = 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'bx;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'bz;
    @(negedge clk) in1 <= 1'bz;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'bz;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'bx;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b0;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b1;
    @(negedge clk) in1 <= 1'b0;
  end
  initial begin
    #19;
    for (int c = 0; c < 43; c++) begin
      $display("FZ S %0d out0=%b out1=%b out2=%b out3=%b", c, out0, out1, out2, out3);
      #20;
    end
  end
  initial begin
    #869;
    $display("FZ F out0 %b", out0);
    $display("FZ F out1 %b", out1);
    $display("FZ F out2 %b", out2);
    $display("FZ F out3 %b", out3);
    $display("FZ END");
    $finish;
  end
endmodule
