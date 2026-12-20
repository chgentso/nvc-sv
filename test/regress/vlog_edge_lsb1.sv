// posedge/negedge on multi-bit unpacked net vectors uses LSB (IEEE 1800-2017 9.4.2)
`timescale 1ns/1ns
module vlog_edge_lsb1;
  logic [7:0] r = 8'b1000_0001;
  wire [7:0] d = r;
  int pos_cnt = 0;
  int neg_cnt = 0;

  always @(posedge d) pos_cnt++;
  always @(negedge d) neg_cnt++;

  initial begin
    #1;
    // Flip MSB only (1->0): must not trigger negedge or posedge
    r = 8'b0000_0001;
    #1;
    if (pos_cnt != 1 || neg_cnt != 0)
      $fatal(1, "MSB flip triggered edge: pos=%0d neg=%0d", pos_cnt, neg_cnt);
    // Flip LSB (1->0): must trigger negedge
    r = 8'b0000_0000;
    #1;
    if (pos_cnt != 1 || neg_cnt != 1)
      $fatal(1, "LSB negedge missed: pos=%0d neg=%0d", pos_cnt, neg_cnt);
    // Flip LSB (0->1): must trigger posedge
    r = 8'b0000_0001;
    #1;
    if (pos_cnt != 2 || neg_cnt != 1)
      $fatal(1, "LSB posedge missed: pos=%0d neg=%0d", pos_cnt, neg_cnt);
    $display("PASSED");
    $finish;
  end
endmodule
