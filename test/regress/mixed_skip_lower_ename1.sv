module ename_leaf #(parameter int P = 9) (
  input logic a,
  output logic y
);
  assign y = a;
endmodule

module mixed_skip_lower_ename1;
  logic a = 1'b1;
  logic y;
  ename_leaf #(.P(9)) u_leaf(.a(a), .y(y));
  ename_vhdl_mon u_mon();
endmodule
