module mixed_kwports1_sub(input next, input In, input [3:0] in_, output [3:0] out, output both);
  assign out = in_ + 4'd1;
  assign both = next & In;
endmodule
