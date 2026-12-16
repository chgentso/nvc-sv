// IEEE 1800-2017 9.4.2: an edge event on a multi-bit expression is
// detected on its least significant bit
module sv_edge_vec1;
  logic [3:0] d = 0;
  int n = 0, p = 0, q = 0;
  always @(edge d) n++;
  always @(posedge d) p++;
  always @(negedge d) q++;
  initial begin
    #1 d = 1;    // 0 -> 1
    #1 d = 0;    // 1 -> 0
    #1 d = 2;    // lsb stays 0
    #1 d = 3;    // 0 -> 1
    #1 d = 'x;   // 1 -> x
    #1 d = 0;    // x -> 0
    #1 d = 'z;   // 0 -> z
    #1 d = 4'b1110;  // z -> 0
    #1;
    if (n != 7 || p != 3 || q != 4) begin
      $display("FAILED: n=%0d p=%0d q=%0d", n, p, q);
      $fatal(1);
    end
    $display("PASSED");
  end
endmodule
