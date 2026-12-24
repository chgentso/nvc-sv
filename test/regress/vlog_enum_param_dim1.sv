// Verify parameter-dependent enum values (including parameters without
// default values in uninstantiated modules) defer constant folding cleanly
// until elaboration.

module leaf (output logic y);
  assign y = 1'b1;
endmodule

module uninst_param_enum #(parameter int BASE) ();
  enum { FIRST = BASE, SECOND } e;
  logic [SECOND-1:0] bus;
  leaf u [SECOND] (.y(bus));
endmodule

module inst_param_enum #(parameter int BASE = 2) (output int count);
  enum { FIRST = BASE, SECOND } e;
  logic [SECOND-1:0] bus;
  leaf u [SECOND] (.y(bus));
  assign count = $bits(bus);
endmodule

module vlog_enum_param_dim1;
  int c;
  inst_param_enum #(.BASE(3)) dut (.count(c));

  initial begin
    #1;
    if (c !== 4) $fatal(1, "expected 4, got %0d", c);
    $display("PASSED");
  end
endmodule
