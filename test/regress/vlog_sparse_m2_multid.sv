`timescale 1ns/1ns

module vlog_sparse_m2_multid;
`ifdef SMALL
   localparam int ROWS = 16;
   localparam int COLS = 32;
   localparam int D1   = 4;
`else
   localparam int ROWS = 1024;
   localparam int COLS = 65536;
   localparam int D1   = 16;
`endif

   logic [7:0]  mem2d [0:ROWS-1][0:COLS-1];
   bit   [15:0] bmem3d [3:0][0:D1-1][0:COLS-1];

   integer errs = 0;

   task automatic check8(input string name, input logic [7:0] got, input logic [7:0] exp);
      if (got !== exp) begin
         $display("FAIL %s: got=%h exp=%h", name, got, exp);
         errs = errs + 1;
      end
   endtask

   task automatic check16(input string name, input logic [15:0] got, input logic [15:0] exp);
      if (got !== exp) begin
         $display("FAIL %s: got=%h exp=%h", name, got, exp);
         errs = errs + 1;
      end
   endtask

   initial begin
      // Untouched reads return default without allocating
      check8("2d untouched 0,0", mem2d[0][0], 8'hxx);
      check8("2d untouched last", mem2d[ROWS-1][COLS-1], 8'hxx);
      check16("3d untouched 0,0,0", bmem3d[0][0][0], 16'h0000);
      check16("3d untouched 3,3,last", bmem3d[3][3][COLS-1], 16'h0000);

      // Write sparse corners (only 2 pages in mem2d, 2 pages in bmem3d)
      mem2d[0][0] = 8'h11;
      mem2d[0][1] = 8'h22;
      mem2d[ROWS-1][COLS-1] = 8'ha5;
      mem2d[ROWS-1][COLS-1][3:0] = 4'hc;

      // NBA & compound op on 2D element
      mem2d[0][0] <= 8'h33;
      bmem3d[3][0][0] = 16'h1234;
      bmem3d[0][3][COLS-1] = 16'hcafe;
      bmem3d[3][0][0] += 16'h000c;

      #1;

      check8("2d[0][0] nba", mem2d[0][0], 8'h33);
      check8("2d[0][1]", mem2d[0][1], 8'h22);
      check8("2d[last][last] ps", mem2d[ROWS-1][COLS-1], 8'hac);
      check8("2d[0][2] untouched", mem2d[0][2], 8'hxx);
      check16("3d[3][0][0] +=", bmem3d[3][0][0], 16'h1240);
      check16("3d[0][3][last]", bmem3d[0][3][COLS-1], 16'hcafe);
      check16("3d[1][1][1] untouched", bmem3d[1][1][1], 16'h0000);

      // Out-of-range and X indices on both dimensions
      mem2d[ROWS][0] = 8'hff;
      mem2d[0][COLS] = 8'hff;
      mem2d[-1][0]   = 8'hff;
      mem2d[0]['x]   = 8'hff;
      check8("2d oor row", mem2d[ROWS][0], 8'hxx);
      check8("2d oor col", mem2d[0][COLS], 8'hxx);
      check8("2d neg row", mem2d[-1][0], 8'hxx);
      check8("2d x col",   mem2d[0]['x], 8'hxx);
      check8("2d[0][0] safe", mem2d[0][0], 8'h33);

      if (errs == 0)
         $display("PASSED");
      else
         $finish(1);
   end
endmodule
