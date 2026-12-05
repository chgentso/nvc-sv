module wave_vlog_mem4;
  // Memories dumped with --dump-arrays: 1-D, 2-D, a net array, int and
  // one-bit elements
  logic [7:0] m1 [0:3];
  logic [3:0] m2 [1:0][0:2];
  wire  [7:0] w1 [3:0];
  int         m3 [2];
  logic       m4 [4];
  logic clk = 0;
  logic [7:0] cnt = 0;
  assign w1[0] = cnt;
  assign w1[1] = m1[1];
  assign w1[2] = 8'h5a;
  assign w1[3] = cnt + 1;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    m1[cnt[1:0]] <= cnt;
    m2[cnt[0]][cnt[2:1] % 3] <= cnt[3:0];
    m3[cnt[0]] <= cnt * 3;
    m4[cnt[1:0]] <= cnt[2];
    cnt <= cnt + 1;
  end
  initial begin #60 $display("m1[1]=%0d", m1[1]); $finish; end
endmodule
