module wide(inout wire [1:0] q); pullup(q[0]); endmodule
module io(inout wire [1:0] p); wire t; wide w(.q({p[1], t})); assign p[0] = t; endmodule
module mixed_alias5;
  integer bad = 0;
  wire [1:0] x; reg [1:0] dx = 2'bzz;
  assign x = dx;
  mixed_alias5_vh u(.a(x));
  initial begin
    #1 if (x !== 2'bz1) bad = bad + 1;
    dx = 2'b10; #1 if (x !== 2'b1x) bad = bad + 1;
    dx = 2'b0z; #1 if (x !== 2'b01) bad = bad + 1;
    if (bad == 0) $display("PASSED"); else $display("FAILED %0d", bad);
  end
endmodule
