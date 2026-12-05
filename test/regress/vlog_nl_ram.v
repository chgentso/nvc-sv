// Netlist-shaped 64x8 RAM from eight 64x1 cells with initial contents,
// a delayed non-blocking write and an asynchronous read.
`include "nlcells/cells.vh"

module vlog_nl_ram;
  reg clk = 0, we = 0;
  reg [5:0] addr = 0;
  reg [7:0] din = 0;
  wire [7:0] dout;
  integer i, errors = 0;
  reg [7:0] model [0:63];

  always #5 clk = ~clk;

  nl_ram64 #(.INIT(64'hf0f0_f0f0_f0f0_f0f0)) u_b0 (.O(dout[0]), .WCLK(clk), .WE(we), .D(din[0]), .A(addr));
  nl_ram64 #(.INIT(64'hcccc_cccc_cccc_cccc)) u_b1 (.O(dout[1]), .WCLK(clk), .WE(we), .D(din[1]), .A(addr));
  nl_ram64 #(.INIT(64'haaaa_aaaa_aaaa_aaaa)) u_b2 (.O(dout[2]), .WCLK(clk), .WE(we), .D(din[2]), .A(addr));
  nl_ram64 #(.INIT(64'h0000_0000_0000_0001)) u_b3 (.O(dout[3]), .WCLK(clk), .WE(we), .D(din[3]), .A(addr));
  nl_ram64 #(.INIT(64'h8000_0000_0000_0000)) u_b4 (.O(dout[4]), .WCLK(clk), .WE(we), .D(din[4]), .A(addr));
  nl_ram64 #(.INIT(64'h0123_4567_89ab_cdef)) u_b5 (.O(dout[5]), .WCLK(clk), .WE(we), .D(din[5]), .A(addr));
  nl_ram64 #(.INIT(64'hffff_ffff_ffff_ffff)) u_b6 (.O(dout[6]), .WCLK(clk), .WE(we), .D(din[6]), .A(addr));
  nl_ram64 u_b7 (.O(dout[7]), .WCLK(clk), .WE(we), .D(din[7]), .A(addr));

  function [7:0] init_word(input [5:0] a);
    reg [63:0] t [0:7];
    integer k;
    begin
      t[0] = 64'hf0f0_f0f0_f0f0_f0f0; t[1] = 64'hcccc_cccc_cccc_cccc;
      t[2] = 64'haaaa_aaaa_aaaa_aaaa; t[3] = 64'h0000_0000_0000_0001;
      t[4] = 64'h8000_0000_0000_0000; t[5] = 64'h0123_4567_89ab_cdef;
      t[6] = 64'hffff_ffff_ffff_ffff; t[7] = 64'h0;
      for (k = 0; k < 8; k = k + 1)
        init_word[k] = t[k][a];
    end
  endfunction

  initial begin
    for (i = 0; i < 64; i = i + 1)
      model[i] = init_word(i);
    // Initial contents
    for (i = 0; i < 64; i = i + 9) begin
      addr = i;
      #1 $display("init [%0d] = %h", addr, dout);
      if (dout !== model[i]) errors = errors + 1;
    end
    // Writes on every third address
    @(negedge clk);
    for (i = 0; i < 64; i = i + 3) begin
      addr = i; din = i * 37 + 5; we = 1;
      model[i] = din;
      @(posedge clk);
      // The write lands 0.1 ns after the edge
      #0.05 if (dout !== init_word(i)) errors = errors + 1;
      #0.1 if (dout !== din) errors = errors + 1;
      @(negedge clk);
    end
    we = 0;
    for (i = 0; i < 64; i = i + 7) begin
      addr = i;
      #1 $display("read [%0d] = %h", addr, dout);
      if (dout !== model[i]) errors = errors + 1;
    end
    $display("%s", errors == 0 ? "PASSED" : "FAILED");
    $finish;
  end
endmodule
