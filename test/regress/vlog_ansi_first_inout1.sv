// First port of an ANSI port list without direction defaults to inout
// Expected values: IEEE 1800-2017 23.2.2.3
module vafi_wire (wire a);
  assign a = 1'b1;
endmodule

module vafi_logic (logic a);
  assign a = 1'b1;
endmodule

module vafi_vec ([3:0] a, b);
  assign a = 4'hA;
  assign b = 4'h5;
endmodule

module vafi_int (integer a);
  assign a = 32'd42;
endmodule

module vlog_ansi_first_inout1;
  wire w1, w2;
  wire [3:0] v1, v2;
  wire [31:0] iv;

  vafi_wire u1 (w1);
  vafi_logic u2 (w2);
  vafi_vec u3 (v1, v2);
  vafi_int u4 (iv);

  initial begin
    #1;
    if (w1 !== 1'b1 || w2 !== 1'b1 || v1 !== 4'hA || v2 !== 4'h5 || iv !== 32'd42)
      $error("got w1=%b w2=%b v1=%h v2=%h iv=%0d", w1, w2, v1, v2, iv);
    else
      $display("PASSED");
  end
endmodule
