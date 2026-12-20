`timescale 1ns/1ns

module vlog_sparse_m3_real_sub #(parameter int N = 16);
   real r [0:N-1];
endmodule

module vlog_sparse_m3_real;
`ifdef SMALL
   localparam int NR  = 32;
   localparam int NSR = 32;
   localparam int MID = 10;
`else
   localparam int NR  = (1 << 22);
   localparam int NSR = (1 << 23);
   localparam int MID = 1024;
`endif

   vlog_sparse_m3_real_sub #(.N(NR)) u_sub();

   real      r  [0:NR-1];
   shortreal sr [0:NSR-1];
   int       idx;
   int       wait_ok = 0;

   integer errs = 0;

   initial begin
      wait (r[5] == 7.5);
      wait_ok = 1;
   end

   initial begin
      // Untouched reads return 0.0 without allocating
      if (r[0] != 0.0 || r[NR-1] != 0.0) begin
         $display("FAIL r untouched");
         errs = errs + 1;
      end
      if (sr[0] != 0.0 || sr[NSR-1] != 0.0) begin
         $display("FAIL sr untouched");
         errs = errs + 1;
      end

      // Sparse writes across page boundaries
      r[0]    = 3.25;
      r[MID]  = -12.5;
      r[NR-1] = 42.125;
      r[5]    = 7.5;

      sr[0]     = 1.5;
      sr[NSR-1] = -8.75;

      // Hierarchical write/read
      u_sub.r[2] = 99.5;

      // Out-of-range and X writes ignored
      r[-1] = 123.0;
      r[NR] = 456.0;
      r['x] = 789.0;

      #1;

      if (r[0] != 3.25 || r[MID] != -12.5 || r[NR-1] != 42.125 || r[1] != 0.0) begin
         $display("FAIL r values: %f %f %f %f", r[0], r[MID], r[NR-1], r[1]);
         errs = errs + 1;
      end
      if (sr[0] != 1.5 || sr[NSR-1] != -8.75 || sr[1] != 0.0) begin
         $display("FAIL sr values: %f %f %f", sr[0], sr[NSR-1], sr[1]);
         errs = errs + 1;
      end
      if (u_sub.r[2] != 99.5 || u_sub.r[3] != 0.0) begin
         $display("FAIL hier real: %f %f", u_sub.r[2], u_sub.r[3]);
         errs = errs + 1;
      end
      if (r[-1] != 0.0 || r[NR] != 0.0 || r['x] != 0.0) begin
         $display("FAIL r oor");
         errs = errs + 1;
      end
      if (wait_ok != 1) begin
         $display("FAIL real wait_ok=%0d", wait_ok);
         errs = errs + 1;
      end

      if (errs == 0)
         $display("PASSED");
      else
         $finish(1);
   end
endmodule
