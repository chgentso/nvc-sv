// Combinational always blocks that call functions assigning their
// result through the function name (Verilog-1995 and ANSI declarations,
// a result built bit by bit in a loop) run as svsim cones; the output
// equals --rtl-islands=off.
module svsim_func1_tab (output [3:0] o, input [1:0] s, input [3:0] d);
  reg [3:0] o_r;
  assign o = o_r;

  function pick;
    input [3:0] v;
    input [1:0] sel;
    begin
      if ((sel[1] ^ sel[0]) === 1'bx)
        pick = (&v || ~|v) ? v[0] : 1'bx;
      else
        pick = v[sel];
    end
  endfunction

  function [3:0] rev(input [3:0] v);
    integer i;
    begin
      for (i = 0; i < 4; i = i + 1)
        rev[i] = v[3 - i];
    end
  endfunction

  always @(s or d)
    o_r = {pick(d, s), pick(rev(d), s), rev(d)} >> 2;
endmodule

module svsim_func1;
  reg [1:0] s = 0;
  reg [3:0] d = 0;
  wire [3:0] o;
  integer i;

  svsim_func1_tab u (o, s, d);

  always @(o) $display("%0t s=%b d=%b o=%b", $time, s, d, o);

  initial begin
    for (i = 0; i < 24; i = i + 1) begin
      #1 d = i * 7 + 3;
      s = i % 4;
      if (i % 5 == 2) s = 2'bx1;
      if (i % 7 == 3) d = 4'b10x1;
    end
    #1 $finish;
  end
endmodule
