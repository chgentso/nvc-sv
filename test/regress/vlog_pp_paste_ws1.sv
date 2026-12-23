`define PREFIX_NAME my_sub
`define MAKE_NAME_EXPAND(prefix, name) prefix``_``name
`define MAKE_NAME(n) `MAKE_NAME_EXPAND(`PREFIX_NAME, n)

`define DECL_PAIR(NAME, VAL) \
  logic [7:0] NAME``_sig; \
  initial NAME``_sig = VAL;

module my_sub_leaf #(parameter int W = 8) (
  input  logic [W-1:0] a,
  output logic [W-1:0] y
);
  assign y = a ^ 8'h5a;
endmodule

module vlog_pp_paste_ws1;
  logic [7:0] a, y;
  `MAKE_NAME(leaf) #(.W(8)) u_leaf (.a(a), .y(y));

  `DECL_PAIR (alpha , 8'h12 )
  `DECL_PAIR ( beta , 8'h34 )

  `define MUL_BASE 4
  `define MUL_EXPR(x) (`MUL_BASE*x)
  `define ARG_VAL 3
  localparam int P = `MUL_EXPR(`ARG_VAL);

  initial begin
    a = 8'hf0;
    #1;
    if (y !== 8'haa) $fatal(1, "y=%h", y);
    if (alpha_sig !== 8'h12 || beta_sig !== 8'h34)
      $fatal(1, "alpha=%h beta=%h", alpha_sig, beta_sig);
    if (P !== 12) $fatal(1, "P=%0d", P);
    $display("PASSED");
  end
endmodule
