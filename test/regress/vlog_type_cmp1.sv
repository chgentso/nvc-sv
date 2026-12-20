// Test type(type(...)) parsing, canonical type equality, and type-param gen case
module vlog_type_cmp_sub #(parameter type T = logic [11:0]) (output int sel);
  case (type(T))
    type(int): initial sel = 1;
    type(byte): initial sel = 2;
    default: initial sel = 0;
  endcase
endmodule

module vlog_type_cmp1;
  int s_int, s_byte, s_def;
  vlog_type_cmp_sub #(bit signed [31:0]) u1(s_int);
  vlog_type_cmp_sub #(bit signed [7:0]) u2(s_byte);
  vlog_type_cmp_sub #(logic [3:0]) u3(s_def);

  typedef int my_aa_int[int];
  typedef int my_aa_wild[*];
  int x;

  initial begin
    if (type(type(x)) !== type(int)) $fatal(1, "nested type");
    if (type(byte) !== type(bit signed [7:0])) $fatal(1, "byte");
    if (type(int) !== type(bit signed [31:0])) $fatal(1, "int");
    if (type(integer) !== type(logic signed [31:0])) $fatal(1, "integer");
    if (type(my_aa_int) === type(my_aa_wild)) $fatal(1, "assoc key");
    #1;
    if (s_int != 1 || s_byte != 2 || s_def != 0)
      $fatal(1, "gen case %0d %0d %0d", s_int, s_byte, s_def);
    $display("PASSED");
  end
endmodule
