// Case/casez/unique-case guarded report processes with local temporaries,
// plus $monitor which must remain syscall (not IPROC_REPORT).

module rep3_dut (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [2:0] op,
  input  logic [3:0] val,
  output logic [3:0] q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q <= 4'h0;
    else q <= val;
  end

  // Casez-guarded report with automatic local procedural variable
  always_ff @(posedge clk) begin
    automatic logic [2:0] masked;
    masked = op;
    if (rst_n) begin
      casez (masked)
        3'b1??: $display("OP_HIGH op=%b val=%h", op, val);
        3'b010: if (val == 4'h0) $warning("OP2_ZERO");
        default: ;
      endcase
    end
  end

  // Unique case inside a report process
  always_ff @(negedge clk) begin
    if (rst_n) begin
      unique case (op[1:0])
        2'd0: ;
        2'd1: if (val > 4'd10) $display("U1_BIG val=%0d", val);
        2'd2: ;
      endcase
    end
  end

  // $monitor must NOT be classified as IPROC_REPORT (stays syscall)
  always_ff @(posedge clk) begin
    if (rst_n && op == 3'b000 && val == 4'h1)
      $monitor("MON q=%h", q);
  end
endmodule

module vlog_island_report3;
  logic       clk = 0;
  logic       rst_n = 0;
  logic [2:0] op = 3'b000;
  logic [3:0] val = 4'h0;
  wire  [3:0] q;

  rep3_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    @(posedge clk); op = 3'b000; val = 4'h1;
    @(posedge clk); op = 3'b001; val = 4'd12;
    @(posedge clk); op = 3'b010; val = 4'h0;
    @(posedge clk); op = 3'b011; val = 4'h5;
    @(posedge clk); op = 3'b101; val = 4'ha;
    @(posedge clk); #1;
    $display("DONE q=%h", q);
    $finish;
  end
endmodule
