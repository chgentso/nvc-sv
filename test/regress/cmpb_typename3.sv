typedef logic [3:0] T;

module sub1 (input T [1:0]);
  initial #1 $display("sub1 %b %b", T[1], T[0]);
endmodule

module sub2 (input n, T [1:0] x);
  initial #1 $display("sub2 %0d %0d", $bits(x), x[1]);
endmodule

module cmpb_typename3;
  wire t [1:0];
  assign t[0] = 1'b0;
  assign t[1] = 1'b1;
  sub1 u1 (.T(t));
  sub2 u2 (.n(1'b0), .x(8'd5));
  wire T [1:0];
  assign T[0] = 1'b1;
  assign T[1] = 1'b1;
  initial #2 $display("top %b%b", T[1], T[0]);
endmodule
