module wave_elab_mir_dut(
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] a,
  output logic [7:0] y
);
  // Internal nets/vars hidden by the default --access=auto plan at -e
  wire  [7:0] hid_w = a ^ 8'h5a;
  logic [7:0] hid_sum;
  bit   [7:0] hid_2s;
  logic [7:0] hid_mem [0:3];

  always_ff @(posedge clk) begin
    if (rst) begin
      hid_sum <= 8'd0;
      hid_2s  <= 8'd0;
      hid_mem[0] <= 8'd0;
      hid_mem[1] <= 8'd0;
      hid_mem[2] <= 8'd0;
      hid_mem[3] <= 8'd0;
    end else begin
      hid_sum <= hid_sum + hid_w;
      hid_2s  <= hid_2s + 8'd3;
      hid_mem[hid_2s[1:0]] <= hid_sum ^ hid_2s;
    end
  end

  assign y = hid_sum ^ hid_2s ^ hid_mem[hid_2s[1:0]];
endmodule

module wave_elab_mir1;
  logic clk = 0;
  logic rst = 1;
  logic [7:0] a = 8'h11;
  logic [7:0] y;

  wave_elab_mir_dut dut(.clk(clk), .rst(rst), .a(a), .y(y));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 0;
    repeat (12) begin
      @(negedge clk);
      a = a + 8'h07;
      $display("t=%0t y=%02h", $time, y);
    end
    $finish;
  end
endmodule
