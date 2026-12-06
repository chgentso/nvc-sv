`timescale 1ns/1ps
// An edge of a sequential UDP input is a change since the process last ran.  A
// flip-flop whose output feeds its own data input through a gate changes the
// data in the same delta cycle as the clock edge: the clock edge must not be
// taken a second time.
primitive tff_dff (q, clr_n, d, ck);
  output q; reg q; input clr_n, d, ck;
  table
    0 ? ?     : ? : 0;
    1 0 (01)  : ? : 0;
    1 1 (01)  : ? : 1;
    1 ? (?0)  : ? : -;
    1 * ?     : ? : -;
    (?1) ? ?  : ? : -;
  endtable
endprimitive

primitive inv_p (y, a);
  output y; input a;
  table
    0 : 1;
    1 : 0;
    x : x;
  endtable
endprimitive

module vlog_udp_edge_loop1;
  reg clk = 0, clr_n = 0;
  wire q, dn;
  integer errors = 0, i;
  inv_p g (dn, q);
  tff_dff f (q, clr_n, dn, clk);
  always #5 clk = ~clk;
  initial begin
    #2 clr_n = 1;
    for (i = 0; i < 6; i = i + 1) begin
      @(posedge clk);
      #1 if (q !== (i % 2 == 0 ? 1'b1 : 1'b0)) begin
        errors = errors + 1;
        $display("cycle %0d: q=%b", i, q);
      end
    end
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule
