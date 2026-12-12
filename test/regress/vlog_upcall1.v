// A subroutine called by its simple name which is not declared in the
// module is looked for in the instances above (IEEE 1800-2017 23.8)
module leaf(output reg [7:0] o);
  initial begin
    #1 o = twice(4) + twice(1);
    bump(3);
  end
endmodule

module mid(output [7:0] o);
  leaf l(o);
  function [7:0] scale(input [7:0] x);
    scale = x * 10;
  endfunction
endmodule

module vlog_upcall1;
  wire [7:0] o;
  integer count = 0;
  mid m(o);
  function [7:0] twice(input [7:0] x);
    twice = x * 2;
  endfunction
  task bump(input integer n);
    count = count + n;
  endtask
  initial begin
    #2 $display("o=%0d count=%0d", o, count);
    if (o !== 10 || count !== 3) $display("FAILED");
    else $display("PASSED");
  end
endmodule
