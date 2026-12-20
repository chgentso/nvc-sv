`timescale 1ns/1ns

module vlog_sparse_m2_uses_sub(input logic [31:0] d, output logic [31:0] q);
   assign q = d ^ 32'h00ff_00ff;
endmodule

module vlog_sparse_m2_uses_mem #(parameter int N = 16, parameter int R = 4, parameter int C = 8);
   logic [31:0] mem [0:N-1];
   logic [7:0]  m2d [0:R-1][0:C-1];
endmodule

module vlog_sparse_m2_uses;
`ifdef SMALL
   localparam int N = 32;
   localparam int R = 4;
   localparam int C = 8;
`else
   localparam int N = (1 << 24);
   localparam int R = 1024;
   localparam int C = 65536;
`endif

   vlog_sparse_m2_uses_mem #(.N(N), .R(R), .C(C)) u_mem();

   logic [31:0] mem [0:N-1];
   logic [31:0] idx;
   logic [31:0] drv;
   wire  [31:0] q_cont = mem[idx];
   wire  [31:0] q_port;
   logic [31:0] q_comb;

   assign mem[3] = drv;

   always_comb begin
      q_comb = mem[idx] + 32'd1;
   end

   vlog_sparse_m2_uses_sub u_sub(.d(mem[idx]), .q(q_port));

   integer errs = 0;
   int ev_count = 0;
   int wait_seen = 0;

   always @(mem[7]) begin
      ev_count = ev_count + 1;
   end

   initial begin
      wait (mem[9] === 32'hcafe_1234);
      wait_seen = 1;
   end

   initial begin
      idx = 0;
      drv = 32'h1122_3344;
      #1;

      // Continuous assign TO mem[3]
      if (mem[3] !== 32'h1122_3344) begin
         $display("FAIL cont target: %h", mem[3]);
         errs = errs + 1;
      end

      // Continuous assign / always_comb / input port FROM mem[idx]
      idx = 3;
      #1;
      if (q_cont !== 32'h1122_3344 || q_comb !== 32'h1122_3345
          || q_port !== (32'h1122_3344 ^ 32'h00ff_00ff)) begin
         $display("FAIL reads idx=3: cont=%h comb=%h port=%h", q_cont, q_comb, q_port);
         errs = errs + 1;
      end

      // Update drv -> mem[3] -> q_cont/q_comb/q_port
      drv = 32'h5566_7788;
      #1;
      if (q_cont !== 32'h5566_7788 || q_comb !== 32'h5566_7789
          || q_port !== (32'h5566_7788 ^ 32'h00ff_00ff)) begin
         $display("FAIL update drv: cont=%h comb=%h port=%h", q_cont, q_comb, q_port);
         errs = errs + 1;
      end

      // Write previously untouched mem[7] -> triggers @(mem[7])
      mem[7] = 32'h0000_0001;
      #1;
      mem[7] = 32'h0000_0002;
      #1;
      if (ev_count < 2) begin
         $display("FAIL ev_count=%0d", ev_count);
         errs = errs + 1;
      end

      // Write previously untouched mem[9] -> wakes wait()
      mem[9] = 32'hcafe_1234;
      #1;
      if (wait_seen != 1) begin
         $display("FAIL wait_seen=%0d", wait_seen);
         errs = errs + 1;
      end

      // Hierarchical element reads and writes (1D and 2D)
      u_mem.mem[0] = 32'haaaa_bbbb;
      u_mem.mem[0][15:8] = 8'hcc;
      u_mem.m2d[R-1][C-1] = 8'h99;
      #1;
      if (u_mem.mem[0] !== 32'haaaa_ccbb || u_mem.mem[1] !== 32'hxxxx_xxxx) begin
         $display("FAIL hier 1d: %h %h", u_mem.mem[0], u_mem.mem[1]);
         errs = errs + 1;
      end
      if (u_mem.m2d[R-1][C-1] !== 8'h99 || u_mem.m2d[R-1][0] !== 8'hxx) begin
         $display("FAIL hier 2d: %h %h", u_mem.m2d[R-1][C-1], u_mem.m2d[R-1][0]);
         errs = errs + 1;
      end

      if (errs == 0)
         $display("PASSED");
      else
         $finish(1);
   end
endmodule
