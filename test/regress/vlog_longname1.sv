// Test library storage of design units whose encoded names exceed NAME_MAX.
`define LONG_A mod_with_very_long_identifier_prefix_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_variant_alpha
`define LONG_B mod_with_very_long_identifier_prefix_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_0123456789abcdef_variant_beta

module `LONG_A (output int y);
  assign y = 11;
endmodule

module `LONG_B (output int y);
  assign y = 22;
endmodule

module vlog_longname1;
  int a, b;
  `LONG_A u_a (.y(a));
  `LONG_B u_b (.y(b));

  initial begin
    #1;
    if (a !== 11 || b !== 22) begin
      $display("FAILED: a=%0d b=%0d", a, b);
      $stop;
    end
    $display("PASSED");
  end
endmodule
