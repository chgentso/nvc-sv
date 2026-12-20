`timescale 1ns/1ns

module vlog_sparse_m2_init;
`ifdef SMALL
   localparam int N4 = 32;
   localparam int N2 = 32;
   localparam int R = 4;
   localparam int C = 8;
   localparam int NW = 16;
   localparam int NR = 16;
`else
   localparam int N4 = (1 << 24);
   localparam int N2 = (1 << 23);
   localparam int R = 1024;
   localparam int C = 65536;
   localparam int NW = (1 << 21);
   localparam int NR = (1 << 22);
`endif

   logic [15:0]  m4 [0:N4-1] = '{default: 16'ha55a};
   bit   [31:0]  m2 [0:N2-1] = '{default: 32'hdead_beef};
   logic [7:0]   m2d [0:R-1][0:C-1] = '{default: '{default: 8'h5a}};
   logic [127:0] mw [0:NW-1] = '{default: 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210};
   real          mr [0:NR-1] = '{default: 3.5};

   integer errs = 0;

   initial begin
      // Untouched reads return configured default with 0 allocations
      if (m4[0] !== 16'ha55a || m4[N4-1] !== 16'ha55a) begin
         $display("FAIL m4 default: %h %h", m4[0], m4[N4-1]);
         errs = errs + 1;
      end
      if (m2[5] !== 32'hdead_beef || m2[N2-1] !== 32'hdead_beef) begin
         $display("FAIL m2 default: %h %h", m2[5], m2[N2-1]);
         errs = errs + 1;
      end
      if (m2d[0][0] !== 8'h5a || m2d[R-1][C-1] !== 8'h5a) begin
         $display("FAIL m2d default: %h %h", m2d[0][0], m2d[R-1][C-1]);
         errs = errs + 1;
      end
      if (mw[0] !== 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210
          || mw[NW-1] !== 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210) begin
         $display("FAIL mw default: %h", mw[0]);
         errs = errs + 1;
      end
      if (mr[0] != 3.5 || mr[NR-1] != 3.5) begin
         $display("FAIL mr default: %f %f", mr[0], mr[NR-1]);
         errs = errs + 1;
      end

      // Write 1 element per array (5 pages total)
      m4[10] = 16'h1234;
      m2[20] = 32'hcafe_babe;
      m2d[R-1][C-1] = 8'h77;
      mw[NW-1] = 128'hffff_0000_aaaa_5555_1111_2222_3333_4444;
      mr[NR-1] = -2.25;

      // Verify written element AND untouched sibling on the same page
      if (m4[10] !== 16'h1234 || m4[11] !== 16'ha55a) begin
         $display("FAIL m4 sib: %h %h", m4[10], m4[11]);
         errs = errs + 1;
      end
      if (m2[20] !== 32'hcafe_babe || m2[21] !== 32'hdead_beef) begin
         $display("FAIL m2 sib: %h %h", m2[20], m2[21]);
         errs = errs + 1;
      end
      if (m2d[R-1][C-1] !== 8'h77 || m2d[R-1][C-2] !== 8'h5a) begin
         $display("FAIL m2d sib: %h %h", m2d[R-1][C-1], m2d[R-1][C-2]);
         errs = errs + 1;
      end
      if (mw[NW-1] !== 128'hffff_0000_aaaa_5555_1111_2222_3333_4444
          || mw[NW-2] !== 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210) begin
         $display("FAIL mw sib: %h %h", mw[NW-1], mw[NW-2]);
         errs = errs + 1;
      end
      if (mr[NR-1] != -2.25 || mr[NR-2] != 3.5) begin
         $display("FAIL mr sib: %f %f", mr[NR-1], mr[NR-2]);
         errs = errs + 1;
      end

      if (errs == 0)
         $display("PASSED");
      else
         $finish(1);
   end
endmodule
