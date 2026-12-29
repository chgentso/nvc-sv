module regdce_svtop;
  logic       clk;
  logic       rst_n;
  logic [7:0] d;
  logic [7:0] q;
  logic       full;

  regdce_fifo #(.DEPTH(8)) u_fifo (
    .clk   (clk),
    .rst_n (rst_n),
    .d     (d),
    .q     (q),
    .full  (full)
  );
endmodule
