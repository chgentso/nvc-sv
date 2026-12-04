module wave_vlog_mem1;
  logic [7:0] m1 [0:15];
  logic [7:0] m2 [0:15];
  logic [7:0] m3 [0:15];
  logic [7:0] m4 [0:15];
  logic [7:0] m5 [0:15];
  logic [7:0] m6 [0:15];
  logic clk = 0;
  logic [7:0] cnt = 0, rd;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    m1[cnt[3:0]] <= cnt; m2[cnt[3:0]] <= cnt + 1; m3[0] <= cnt;
    m4[1] <= cnt; m5[2] <= cnt; m6[3] <= cnt;
    cnt <= cnt + 1; rd <= m1[cnt[3:0]] + m2[1] + m3[0];
  end
  initial begin #100 $display("rd=%0d", rd); $finish; end
endmodule
