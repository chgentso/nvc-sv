module cmpb_parenstar1;
  reg a = 0, b = 0, c;
  always @ (*
  ) c = a & b;
  initial begin
    #1 a = 1; b = 1;
    #1 $display("%b", c);
  end
endmodule
