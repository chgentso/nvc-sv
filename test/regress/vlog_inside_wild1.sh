set -xe

# IEEE 1800-2017 11.4.13 and 12.5.4: set membership (inside) and case inside
# compare all integral items with asymmetric wildcard equality (==?),
# including concatenations, variables, and array elements containing ?/z/x
# bits.  Wildcard equality (==? / !=?) must also preserve X/Z literals under
# --2state=all inside RTL islands.

cat >inside_wild1.sv <<'EOF2'
module comb_wild (
  input  logic [15:0] insn,
  output logic        is_cat,
  output logic        is_weq,
  output logic        is_case
);
  assign is_cat = insn inside {{9'b?_????_????, 7'b1101111}};
  assign is_weq = (insn ==? {9'b?_????_????, 7'b1101111});
  always_comb begin
    is_case = 1'b0;
    case (insn) inside
      {9'b?_????_????, 7'b1101111}: is_case = 1'b1;
      default:                      is_case = 1'b0;
    endcase
  end
endmodule

module inside_wild1;
  logic [15:0] insn;
  logic        is_cat, is_weq, is_case;
  comb_wild dut (.insn, .is_cat, .is_weq, .is_case);

  logic [7:0]  pat_var;
  logic [7:0]  fixed_arr [0:1];
  logic [7:0]  dyn_arr [];
  logic        r;

  initial begin
    insn = 16'h12ef;
    #1;
    if (is_cat !== 1'b1 || is_weq !== 1'b1 || is_case !== 1'b1)
      $fatal(1, "expected match for 16'h12ef: cat=%b weq=%b case=%b",
             is_cat, is_weq, is_case);

    insn = 16'h1200;
    #1;
    if (is_cat !== 1'b0 || is_weq !== 1'b0 || is_case !== 1'b0)
      $fatal(1, "expected mismatch for 16'h1200: cat=%b weq=%b case=%b",
             is_cat, is_weq, is_case);

    // Variable and array elements with wildcard bits (4-state mode)
    pat_var = 8'b1010_????;
    if (pat_var === 8'b1010_zzzz) begin
      if ((8'b1010_0101 inside {pat_var}) !== 1'b1)
        $fatal(1, "var wildcard match failed");
      if ((8'b1011_0101 inside {pat_var}) !== 1'b0)
        $fatal(1, "var wildcard mismatch failed");

      // Asymmetric wildcard semantics: LHS X is not a wildcard
      r = (4'b10x0 inside {4'b10?0});
      if (r !== 1'b1) $fatal(1, "4'b10x0 inside 4'b10?0 got %b", r);
      r = (4'b10x0 inside {4'b1000});
      if (r !== 1'bx) $fatal(1, "4'b10x0 inside 4'b1000 got %b", r);
      r = (4'b10x0 inside {4'b0000});
      if (r !== 1'b0) $fatal(1, "4'b10x0 inside 4'b0000 got %b", r);

      fixed_arr[0] = 8'b0101_????;
      fixed_arr[1] = 8'b1100_????;
      if ((8'b1100_0011 inside {fixed_arr}) !== 1'b1)
        $fatal(1, "fixed array wildcard match failed");
      if ((8'b0000_0011 inside {fixed_arr}) !== 1'b0)
        $fatal(1, "fixed array wildcard mismatch failed");

      dyn_arr = new[2];
      dyn_arr[0] = 8'b0011_????;
      dyn_arr[1] = 8'b1001_????;
      if ((8'b1001_1110 inside {dyn_arr}) !== 1'b1)
        $fatal(1, "dyn array wildcard match failed");
      if ((8'b1111_1110 inside {dyn_arr}) !== 1'b0)
        $fatal(1, "dyn array wildcard mismatch failed");
    end

    $display("PASSED");
    $finish;
  end
endmodule
EOF2

nvc --work=w4  -a inside_wild1.sv -e inside_wild1 -r inside_wild1 >o4.txt 2>&1
grep -q 'PASSED' o4.txt

nvc --work=w4o -a inside_wild1.sv -e --rtl-islands=off inside_wild1 -r inside_wild1 >o4o.txt 2>&1
grep -q 'PASSED' o4o.txt

nvc --work=w2  -a inside_wild1.sv -e --2state=all inside_wild1 -r inside_wild1 >o2.txt 2>&1
grep -q 'PASSED' o2.txt

nvc --work=w2o -a inside_wild1.sv -e --2state=all --rtl-islands=off inside_wild1 -r inside_wild1 >o2o.txt 2>&1
grep -q 'PASSED' o2o.txt
