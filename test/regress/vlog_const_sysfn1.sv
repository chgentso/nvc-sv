// Verify IEEE 1800-2017 11.2.1 constant system functions ($typename,
// conversion functions, and bit-vector functions) in constant expressions.

module vlog_const_sysfn1;
  typedef logic [7:0] byte_u_t;
  byte_u_t sample_var;

  localparam string TN_VAR  = $typename(sample_var);
  localparam string TN_TYPE = $typename(int);
  localparam real   R_BITS  = $bitstoreal(64'h4008000000000000); // 3.0
  localparam logic [63:0] B_REAL = $realtobits(3.0);
  localparam real   R_ITOR  = $itor(42);
  localparam int    ONES    = $countones(8'b10110100);
  localparam bit    OH1     = $onehot(4'b0100);
  localparam bit    OH0     = $onehot0(4'b0000);
  localparam bit    UNK0    = $isunknown(4'b1010);
  localparam bit    UNK1    = $isunknown(4'b10x0);

  initial begin
    if (TN_VAR != "logic[7:0]")
      $fatal(1, "TN_VAR=%s", TN_VAR);
    if (TN_TYPE != "int")
      $fatal(1, "TN_TYPE=%s", TN_TYPE);
    if (R_BITS != 3.0)
      $fatal(1, "R_BITS=%f", R_BITS);
    if (B_REAL !== 64'h4008000000000000)
      $fatal(1, "B_REAL=%h", B_REAL);
    if (R_ITOR != 42.0)
      $fatal(1, "R_ITOR=%f", R_ITOR);
    if (ONES !== 4 || OH1 !== 1'b1 || OH0 !== 1'b1 || UNK0 !== 1'b0 || UNK1 !== 1'b1)
      $fatal(1, "bitvec mismatch: ones=%0d oh1=%b oh0=%b unk=%b/%b",
             ONES, OH1, OH0, UNK0, UNK1);
    $display("PASSED");
  end
endmodule
