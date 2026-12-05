module wave_vlog_mem5;
  // Limits of --dump-arrays: per array, in total and an exact include
  logic [7:0]  tiny [0:15];      // 128 bits
  logic [31:0] big [0:4095];      // 128K bits
  logic [31:0] huge [0:65535];    // 2M bits, over the default limit
  logic clk = 0;
  logic [7:0] cnt = 0;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    tiny[cnt[3:0]] <= cnt;
    big[cnt * 3] <= cnt;
    huge[65535 - cnt] <= {4{cnt}};
    cnt <= cnt + 1;
  end
  for (genvar i = 0; i < 18; i++) begin : g
    logic [7:0] r [0:15];         // 128 bits each
    always @(posedge clk) r[cnt[3:0]] <= cnt + i;
  end
  initial begin #40 $display("cnt=%0d", cnt); $finish; end
endmodule
