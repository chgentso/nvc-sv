// Release of forced nets svsim drives: a combinational output and a
// clock copy (SVSIM_CF_COPY) that a kernel process and a flip-flop look
// at.  A released net takes the value of its writer at once (IEEE
// 1800-2017 10.6.2: a read right after the release sees it), with one
// event when that differs, as --rtl-islands=off does (the kernel drivers
// of the net are not those of svsim: a release must not go through their
// value)

module svsim_release1_and(input a, input b, output y);
   assign y = a & b;
endmodule

module svsim_release1_buf(input i, output o);
   assign o = i;
endmodule

module svsim_release1_reg(input clk, input [7:0] d, output reg [7:0] q = 0);
   always @(posedge clk) q <= d;
endmodule

module svsim_release1;
   reg a = 0, b = 1, clk = 0;
   reg [7:0] d = 8'h01;
   wire y, c1, c2;
   wire [7:0] q;
   svsim_release1_and u(a, b, y);
   svsim_release1_buf b1(clk, c1);
   svsim_release1_buf b2(c1, c2);
   svsim_release1_reg r(c2, d, q);

   always #5 clk = ~clk;

   always @(posedge y) $display("%0t posedge y", $time);
   always @(negedge y) $display("%0t negedge y", $time);
   always @(posedge c2) $display("%0t posedge c2 q=%h", $time, q);
   always @(negedge c2) $display("%0t negedge c2 q=%h", $time, q);

   initial begin
      #12 a = 1;
      #10 force u.y = 1'b0;
      #10 release u.y;            // Writer gives 1: one posedge, y=1
      $display("%0t released y=%b", $time, y);
      #10 force u.y = 1'b1;
      #5 a = 0;
      #5 release u.y;             // Writer gives 0: one negedge, y=0
      $display("%0t released y=%b", $time, y);
      #10 force u.y = 1'b0;
      #10 release u.y;            // Writer gives 0: no event
      $display("%0t released y=%b", $time, y);
   end

   initial begin
      repeat (6) @(negedge clk) d = d * 8'd3 + 8'd1;
      force b2.o = 1'b0;
      repeat (3) @(negedge clk) d = d * 8'd3 + 8'd1;
      release b2.o;               // At a negedge: still 0, no edge
      $display("%0t released c2=%b", $time, c2);
      repeat (2) @(negedge clk) d = d * 8'd3 + 8'd1;
      @(posedge clk) force b2.o = 1'b1;
      repeat (2) @(negedge clk) d = d * 8'd3 + 8'd1;
      @(posedge clk) release b2.o;   // At a posedge: still 1, no edge
      $display("%0t released c2=%b", $time, c2);
      repeat (3) @(negedge clk) d = d * 8'd3 + 8'd1;
      #2 $finish;
   end
endmodule
