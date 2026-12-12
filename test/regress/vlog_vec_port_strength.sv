// Weak strength on vector ports (input, output, inout) must be preserved
// when inspecting bit-selects with %v inside the child module.
`timescale 1ps/1ps
module sub_in(inout wire [1:0] p1, input wire [1:0] p2, inout wire s);
  initial begin
    #20;
    if ($sformatf("%v%v", p1[1], p1[0]) != "We0We1"
        || $sformatf("%v%v", p2[1], p2[0]) != "We0We1"
        || $sformatf("%v", s) != "We1") begin
      $display("FAIL sub_in: p1=%v%v p2=%v%v s=%v", p1[1], p1[0], p2[1], p2[0], s);
      $finish;
    end
  end
endmodule

module sub_out(output wire [1:0] p);
  assign (weak1, weak0) p[0] = 1'b1;
  initial begin
    #20;
    if ($sformatf("%v", p[0]) != "We1") begin
      $display("FAIL sub_out: p0=%v", p[0]);
      $finish;
    end
  end
endmodule

module vlog_vec_port_strength;
  wire [1:0] b, a;
  wire s;
  logic [1:0] w = 2'bzz;

  assign (weak1, weak0) b = w;
  assign (weak1, weak0) s = w[0];

  sub_in u1(.p1(b), .p2(b), .s(s));
  sub_out u2(.p(a));

  initial begin
    #10 w = 2'b01;
    #20;
    if ($sformatf("%v%v", b[1], b[0]) != "We0We1"
        || $sformatf("%v", a[0]) != "We1") begin
      $display("FAIL top: b=%v%v a0=%v", b[1], b[0], a[0]);
      $finish;
    end
    $display("PASSED");
    $finish;
  end
endmodule
