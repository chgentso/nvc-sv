// Child module with a jumper between Q and R and a separate plain inout P
module jx(.P(p), .Q(w), .R(w), .oe(oe)); inout wire p; inout wire w; input oe;
  assign p = oe ? 1'b0 : 1'bz;
endmodule
module mixed_alias4;
  integer bad = 0;
  wire x; reg oe = 0; reg dx = 1'bz;
  assign x = dx;
  mixed_alias4_vh u(.a(x), .oe(oe));
  initial begin
    #1 if (x !== 1'bz) bad = bad + 1;
    oe = 1; #1 if (x !== 1'b0) bad = bad + 1;
    oe = 0; dx = 1; #1 if (x !== 1'b1) bad = bad + 1;
    dx = 1'bz; #1 if (x !== 1'bz) bad = bad + 1;
    #3 if (bad == 0) $display("PASSED"); else $display("FAILED %0d", bad);
  end
endmodule
