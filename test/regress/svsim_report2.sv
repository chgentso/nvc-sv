// svsim M3 clocked R-cone test 2:
// - $finish inside a clocked R-cone at exact pre-edge value and time
// - pre-edge visibility when FF NBA updates the same counter on the same posedge
// - generate-if R-cone

module svsim_rep2_dut #(
  parameter bit ENABLE_GEN_CHK = 1'b1
) (
  input  logic       clk,
  input  logic       rst_n,
  output logic [7:0] cnt_out
);
  logic [7:0] cnt;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)
      cnt <= 8'd0;
    else
      cnt <= cnt + 8'd1;
  end

  assign cnt_out = cnt;

  // Same posedge as cnt <= cnt + 1: must see pre-edge cnt == 5 and $finish
  always_ff @(posedge clk) begin
    if (rst_n && cnt == 8'd5) begin
      $display("%m: @%0t STOP_AT cnt=%0d", $time, cnt);
      $finish;
    end
  end

  // Generate-if R-cone
  generate
    if (ENABLE_GEN_CHK) begin : g_chk
      always_ff @(posedge clk) begin
        if (rst_n && cnt == 8'd3)
          $display("%m: @%0t GEN_CHK cnt=%0d", $time, cnt);
      end
    end
  endgenerate
endmodule

module svsim_report2;
  logic       clk = 0;
  logic       rst_n = 0;
  wire  [7:0] cnt_out;

  svsim_rep2_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    #500 $display("FAIL_DID_NOT_FINISH");
    $finish;
  end

  final begin
    $display("FINAL @%0t cnt_out=%0d", $time, cnt_out);
  end
endmodule
