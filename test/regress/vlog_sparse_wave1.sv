`timescale 1ns/1ns

module vlog_sparse_wave1;
   localparam int SIZE = (1 << 27);

   logic        clk = 0;
   logic [7:0]  cnt = 0;
   logic [31:0] memory [0 : SIZE - 1];

   always #5 clk = ~clk;

   always @(posedge clk) begin
      cnt <= cnt + 8'd1;
      memory[cnt] <= {24'ha5a500, cnt};
   end

   initial begin
      repeat (6) @(posedge clk);
      #1;
      if (memory[0] !== 32'ha5a50000 || memory[5] !== 32'ha5a50005) begin
         $display("FAIL: memory[0]=%h memory[5]=%h", memory[0], memory[5]);
         $finish(1);
      end
      $display("PASSED");
      $finish;
   end
endmodule
