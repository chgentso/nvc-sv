`timescale 1ps/1ps
module mixed_input_logic_c(
  input logic a,
  input wire logic b,
  input var logic c,
  input wire d,
  input e,
  input logic [1:0] v,
  input wire logic [1:0] w,
  inout wire wx,
  inout wire sx
);
  assign (weak1, weak0) wx = 1'bx;
  assign (strong1, strong0) sx = 1'bx;

  initial begin
    #10;
    if ($sformatf("%v %v %v %v %v %v%v %v%v",
                  a, b, c, d, e, v[1], v[0], w[1], w[0])
        == "We1 We1 St1 We1 We1 We1We0 We0We1")
      $display("SV_IN_PASSED");
    else
      $display("FAIL mixed_input_logic_c: a=%v b=%v c=%v d=%v e=%v v=%v%v w=%v%v",
               a, b, c, d, e, v[1], v[0], w[1], w[0]);
  end
endmodule

module mixed_input_logic_pv;
  wire s;
  wire [1:0] v;
  assign (weak1, weak0) s = 1'b1;
  assign (weak1, weak0) v = 2'b10;

  mixed_input_logic_pv_sub u(.a(s), .b(s), .c(s), .v(v), .w(v));
endmodule

module mixed_input_logic_pv_sub(
  input logic a,
  input wire logic b,
  input var logic c,
  input logic [1:0] v,
  input wire logic [1:0] w
);
  initial begin
    #10;
    if ($sformatf("%v %v %v %v%v %v%v", a, b, c, v[1], v[0], w[1], w[0])
        == "We1 We1 We1 We1We0 We1We0")
      $display("PV_PASSED");
    else
      $display("FAIL pv_sub: a=%v b=%v c=%v v=%v%v w=%v%v",
               a, b, c, v[1], v[0], w[1], w[0]);
  end
endmodule
