// A bind directive before the declaration of its target module
module checker_m (input logic [3:0] v);
  initial #1 $display("checker sees %0d", v);
endmodule

bind target_m checker_m chk (.v(val));

module target_m;
  logic [3:0] val = 4'd9;
endmodule

module cmpb_bindlater1;
  target_m t ();
endmodule
