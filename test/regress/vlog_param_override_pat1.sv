// Assignment-pattern overrides via defparam, parameterized classes, and
// dependent packed struct parameters
module sub_arr #(
  parameter int W = 4,
  parameter logic [W-1:0] A[2] = '{default: 0}
);
  localparam int BITS = $bits(A[0]);
endmodule

module sub_struct;
  parameter int W = 4;
  typedef struct packed {
    logic [W-1:0] a;
    logic [W-1:0] b;
  } s_t;
  parameter s_t S = '{a: 0, b: 0};
endmodule

class cls_arr #(
  type T = logic [3:0],
  T A[2] = '{0, 0}
);
  static function int get1();
    return int'(A[1]);
  endfunction
  static function int bits();
    return $bits(A[0]);
  endfunction
endclass

module vlog_param_override_pat1;
  sub_arr u_def ();
  defparam u_def.W = 8;
  defparam u_def.A = '{8'd7, 8'd199};

  sub_struct #(.W(8), .S('{a: 8'd5, b: 8'd201})) u_st ();

  initial begin
    #1;
    if (u_def.BITS != 8 || u_def.A[0] !== 8'd7 || u_def.A[1] !== 8'd199)
      $fatal(1, "defparam mismatch");
    if (u_st.S.a !== 8'd5 || u_st.S.b !== 8'd201)
      $fatal(1, "struct override mismatch: %h", u_st.S);
    if (cls_arr#(logic [7:0], '{8'd9, 8'd211})::get1() != 211
        || cls_arr#(logic [7:0], '{8'd9, 8'd211})::bits() != 8)
      $fatal(1, "class pattern param mismatch");
    $display("PASSED");
  end
endmodule
