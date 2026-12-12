module jmp_pe2(.A(w), .B(w));
  inout w;
  wire w;
endmodule

module jmp3_drv(.A(w), .B(w), .C(w), .oe(oe), .d(d));
  inout w;
  input oe, d;
  wire w;
  assign w = oe ? d : 1'bz;
endmodule

module mid_jmp(inout wire A, inout wire B);
  jmp_pe2 j(.A(A), .B(B));
endmodule

module wrap_jmp(inout wire A, inout wire B, inout wire C);
  mid_jmp m(.A(A), .B(B));
  wire c_int;
  assign C = c_int;
endmodule
