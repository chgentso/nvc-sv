// $finish and $fatal inside R-cone report processes, plus async-reset +
// clocked report firing on both negedge rst_n and posedge clk, and final
// block visibility of committed NBA values.

module rep5_dut (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [1:0] mode,
  input  logic [7:0] val,
  output logic [7:0] q
);
  logic [7:0] internal_cnt;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      internal_cnt <= 8'h00;
      q            <= 8'h00;
    end else begin
      internal_cnt <= internal_cnt + 8'h01;
      q            <= val;
    end
  end

  // Async-reset + clocked report
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)
      $display("%m %0t ASYNC_RST cnt=%h", $time, internal_cnt);
    else if (val == 8'haa)
      $display("%m %0t HIT_AA cnt=%h q=%h", $time, internal_cnt, q);
  end

  // $finish / $fatal inside clocked R-cone
  always_ff @(posedge clk) begin
    if (rst_n && mode == 2'd1 && internal_cnt == 8'h03) begin
      $display("%m %0t RCONE_FINISH cnt=%h q=%h", $time, internal_cnt, q);
      $finish;
    end else if (rst_n && mode == 2'd2 && internal_cnt == 8'h03) begin
      $fatal(1, "%m %0t RCONE_FATAL cnt=%h q=%h", $time, internal_cnt, q);
    end
  end
endmodule

module vlog_island_report5;
  logic       clk = 0;
  logic       rst_n = 1;
  logic [1:0] mode = 2'd1;
  logic [7:0] val = 8'h11;
  wire  [7:0] q;

  rep5_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    if ($test$plusargs("fatal"))
      mode = 2'd2;
    #2 rst_n = 0;
    #6 rst_n = 1;
    @(posedge clk); val <= 8'h22;
    @(posedge clk); val <= 8'haa;
    @(posedge clk); val <= 8'h33;
    @(posedge clk); val <= 8'h44;
    @(posedge clk); val <= 8'h55;
    #20 $display("SHOULD_NOT_REACH");
    $finish;
  end

  final begin
    $display("FINAL q=%h", q);
  end
endmodule
