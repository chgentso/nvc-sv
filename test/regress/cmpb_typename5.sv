typedef logic [3:0] T;

module sub (.T(x));
  input x;
  initial #1 $display("%b", x);
endmodule

module cmpb_typename5;
  sub u (.T(1'b1));
endmodule
