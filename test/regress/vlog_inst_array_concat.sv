module bit1 (input a, output y);
  assign y = a;
endmodule

module vlog_inst_array_concat;
  logic [3:0] in = 4'b1010;
  logic [7:0] out;
  logic [5:0] w;
  logic [1:0] lo = 2'b01;

  // A 1-bit port on 8 instances, connection parts of width 4
  bit1 mc[7:0] (.a({in[3:0], in[3:0]}), .y(out));

  // Parts that straddle the element boundaries (2-bit ports)
  bit1 mb[5:0] (.a({in[3:1], lo[1:0], in[0]}), .y(w));

  initial begin
    #1;
    if (out !== 8'hAA) $fatal(1, "out=%b", out);
    if (w !== 6'b101_01_0) $fatal(1, "w=%b", w);
    $display("PASSED");
  end
endmodule
