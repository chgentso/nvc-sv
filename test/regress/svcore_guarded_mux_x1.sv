module svcore_guarded_mux_x1_dut(
  input  logic        clk,
  input  logic        rst,
  input  logic        valid,
  input  logic [31:0] din,
  output logic [31:0] dout_mux,
  output logic [31:0] dout_and,
  output logic [31:0] dout_or,
  output logic [31:0] dout_clean
);
  logic [31:0] pipe_x; // intentionally unreset -> carries X
  logic [31:0] cnt;

  always_ff @(posedge clk) begin
    if (rst)
      cnt <= 32'd0;
    else
      cnt <= cnt + 32'd1;
    if (valid)
      pipe_x <= din;
  end

  assign dout_mux   = valid ? pipe_x : (cnt ^ 32'h55AA_55AA);
  assign dout_and   = {32{valid}} & pipe_x;
  assign dout_or    = {32{~valid}} | pipe_x;
  assign dout_clean = cnt + 32'd7;
endmodule

module svcore_guarded_mux_x1;
  logic        clk = 0, rst = 1, valid = 0;
  logic [31:0] din = 32'd0;
  logic [31:0] dout_mux, dout_and, dout_or, dout_clean;

  svcore_guarded_mux_x1_dut dut(clk, rst, valid, din,
                                dout_mux, dout_and, dout_or, dout_clean);
  always #5 clk = ~clk;

  initial begin
    @(posedge clk); #1;
    rst = 0;
    // 1. valid=0 while pipe_x is X -> outputs must all be clean 2-state
    @(posedge clk); #1;
    $display("M1 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    // 2. valid=1 while pipe_x is X -> must bail to _4s and expose X, keeping dout_clean exact
    valid = 1; din = 32'hCAFE_BABE;
    #1;
    $display("M2 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    // 3. After posedge, pipe_x is now 2-state CAFE_BABE
    @(posedge clk); #1;
    $display("M3 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    // 4. Inject partial X into pipe_x, then gate off with valid=0
    din = 32'h1234_XX78;
    @(posedge clk); #1;
    $display("M4 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    valid = 0;
    #1;
    $display("M5 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    // 5. valid=1'bx -> must bail to _4s
    valid = 1'bx;
    #1;
    $display("M6 %h %h %h %h", dout_mux, dout_and, dout_or, dout_clean);

    $finish;
  end
endmodule
