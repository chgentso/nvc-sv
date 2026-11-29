// Combinational loops in svsim bodies stop at the delta cycle limit as
// with --rtl-islands=off: through an always_comb block that reads its own
// output, and through continuous assignments in two instances
module l_proc(input logic en, output logic y);
  logic a;
  always_comb a = ~(a & en);
  assign y = a;
endmodule

module l_half(input logic i, input logic en, output logic o);
  assign o = ~(i & en);
endmodule

module l_buf(input logic i, output logic o);
  assign o = i;
endmodule

module svsim_comb3;
  logic en1 = 0, en2 = 0;
  wire y, o1, o2;
  l_proc up(.en(en1), .y);
  l_half h1(.i(o2), .en(en2), .o(o1));
  l_buf  b2(.i(o1), .o(o2));
  initial begin
    #5;
    if ($test$plusargs("assign"))
      en2 = 1;
    else
      en1 = 1;
    #5 $display("not reached y=%b o1=%b", y, o1);
  end
endmodule
