module gen_part #(parameter int AW = 64) (
  input  logic [31:0] lo,
  input  logic [31:0] hi,
  output logic        oob
);
  generate
    if (AW < 32) begin : g_lt32
      always_comb oob = |lo[31:AW] || |hi;
    end
    else if (AW < 64) begin : g_lt64
      always_comb oob = |hi[31:AW-32];
    end
    else begin : g_ge64
      always_comb oob = 1'b0;
    end
  endgenerate
endmodule

module param_override_part #(parameter int P = 64) (
  input  logic [31:0] v,
  output logic [7:0]  top_byte
);
  assign top_byte = v[31:P];
endmodule

module vlog_part_select_param1;
  logic [31:0] lo, hi;
  logic oob16, oob40, oob64;
  logic [7:0] tb;

  gen_part #(.AW(16)) u16 (.lo(lo), .hi(hi), .oob(oob16));
  gen_part #(.AW(40)) u40 (.lo(lo), .hi(hi), .oob(oob40));
  gen_part #(.AW(64)) u64 (.lo(lo), .hi(hi), .oob(oob64));
  param_override_part #(.P(24)) uov (.v(lo), .top_byte(tb));

  initial begin
    lo = 32'ha500_0001;
    hi = 32'h0000_00ff;
    #1;
    if (oob16 !== 1'b1 || oob40 !== 1'b0 || oob64 !== 1'b0)
      $fatal(1, "case 1: oob16=%b oob40=%b oob64=%b", oob16, oob40, oob64);
    if (tb !== 8'ha5)
      $fatal(1, "case 1: tb=%h", tb);

    lo = 32'h0000_ffff;
    hi = 32'h0000_0100;
    #1;
    if (oob16 !== 1'b1 || oob40 !== 1'b1 || oob64 !== 1'b0)
      $fatal(1, "case 2: oob16=%b oob40=%b oob64=%b", oob16, oob40, oob64);

    hi = 32'h0000_0000;
    #1;
    if (oob16 !== 1'b0 || oob40 !== 1'b0 || oob64 !== 1'b0)
      $fatal(1, "case 3: oob16=%b oob40=%b oob64=%b", oob16, oob40, oob64);

    $display("PASSED");
  end
endmodule
