module leaf(input logic clk, input logic a, output logic y);
  always_ff @(posedge clk) y <= a;
endmodule

module chk(input logic clk, input logic a, input logic y);
  for (genvar i = 0; i < 2; i++) begin : g
    logic r;
    always_ff @(posedge clk) r <= a ^ y;
  end
endmodule

bind leaf chk u_chk(.*);

module vlog_skip_lower_bind1;
  logic clk = 1'b0;
  logic a = 1'b1;
  logic y;

  leaf u_leaf(.clk(clk), .a(a), .y(y));

  initial begin
    #1 clk = 1'b1;
    #1;
    if (y !== 1'b1) begin
      $display("FAIL y=%b", y);
      $fatal(1);
    end
    $display("PASSED");
    $finish;
  end
endmodule
