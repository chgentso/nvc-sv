// Flip-flop commits of --sv-engine=fast: wide 2-state and 4-state
// registers, partial writes, x and z values, several registers per cone
module commit_dut(input logic clk, input logic [7:0] d, input logic sel,
                  output bit [99:0] w2, output logic [129:0] w4,
                  output int cnt, output logic [7:0] lo, output logic [7:0] hi);
  always_ff @(posedge clk) begin
    w2 <= {d, w2[99:8]};
    cnt <= cnt + d;
  end
  always_ff @(posedge clk) begin
    if (sel) w4[129:120] <= {2'bxz, d};
    else w4 <= {w4[121:0], d};
  end
  always_ff @(posedge clk) begin
    lo <= d;
    hi <= sel ? 8'hzz : ~d;
    lo[0] <= sel;
  end
endmodule

module svsim_commit1;
  logic clk = 0, sel = 0;
  logic [7:0] d = 8'h5a;
  wire [99:0] w2;
  wire [129:0] w4;
  wire [7:0] lo, hi;
  int cnt;
  commit_dut u(.*);
  always #5 clk = ~clk;
  always @(negedge clk)
    $display("%0t w2=%h w4=%h cnt=%0d lo=%h hi=%h", $time, w2, w4, cnt, lo, hi);
  initial begin
    #22 d = 8'hff;
    #20 sel = 1;
    #20 d = 8'hx1;
    #20 sel = 0;
    #10 d = 8'h00;
    #30 $finish;
  end
endmodule
