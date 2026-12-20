package expr_pkg;
  function automatic logic pkg_and_fn(input logic a, input logic b);
    return a && b;
  endfunction

  class ExprCls;
    function automatic logic cls_or_fn(input logic x, input logic y);
      if (x || y)
        return 1'b1;
      else
        return 1'b0;
    endfunction
  endclass
endpackage

module expr_sub(
  input  logic       a,
  input  logic       b,
  input  logic       c,
  input  logic       sel,
  input  logic [7:0] bus,
  output logic       y_and,
  output logic       y_or,
  output logic       y_xor,
  output logic       y_xnor,
  output logic       y_bit_and,
  output logic       y_bit_or,
  output logic       y_not,
  output logic       y_tern,
  output logic [7:0] y_mask
);
  assign y_and     = a && b;
  assign y_or      = a || b;
  assign y_xor     = a ^ b;
  assign y_xnor    = a ~^ b;
  assign y_bit_and = a & b;
  assign y_bit_or  = a | b;
  assign y_not     = !a;
  assign y_tern    = sel ? (a && c) : (b || c);
  // Multi-bit bitwise masking should not emit 1-bit boolean expression bins
  assign y_mask    = bus & 8'h0f;

  // coverage off
  wire y_off = a && b;
  // coverage on
endmodule

module vlog_cover_expr;
  logic       a, b, c, sel;
  logic [7:0] bus;
  logic       y_and, y_or, y_xor, y_xnor, y_bit_and, y_bit_or, y_not, y_tern;
  logic [7:0] y_mask;
  logic       comb_out;
  logic       ff_out;
  logic       clk;
  int         sc_calls;
  int         rel_hits;
  int         case_hits;
  int         loop_hits;

  wire net_decl_and = a && c;

  expr_sub u0 (
    .a(a), .b(b), .c(c), .sel(sel), .bus(bus),
    .y_and(y_and), .y_or(y_or), .y_xor(y_xor), .y_xnor(y_xnor),
    .y_bit_and(y_bit_and), .y_bit_or(y_bit_or), .y_not(y_not),
    .y_tern(y_tern), .y_mask(y_mask)
  );

  function automatic logic side_fx(input logic v);
    sc_calls++;
    return v;
  endfunction

  function automatic logic fn_eq(input logic [3:0] x, input logic [3:0] y);
    return (x == y);
  endfunction

  task automatic tsk_rel(input logic [3:0] x, input logic [3:0] y);
    if ((x != y) && (x < y))
      rel_hits++;
    else if (x > y)
      rel_hits += 2;
  endtask

  always_comb begin
    comb_out = (a && b) || (c && !sel);
  end

  always_ff @(posedge clk) begin
    if (sel && (a == b))
      ff_out <= 1'b1;
    else
      ff_out <= 1'b0;
  end

  initial begin
    automatic expr_pkg::ExprCls cls = new();
    logic p_res, c_res;
    int i;
    logic x_sig;

    clk = 0;
    sc_calls = 0;
    rel_hits = 0;
    case_hits = 0;
    loop_hits = 0;
    a = 0; b = 0; c = 0; sel = 0; bus = 8'haa;
    #1;

    // Exercise 00, 10, 11 (leave 01 unhit on y_xor/y_xnor in this run?
    // Actually hit 10 and 11, leave 01 unhit on u0.y_and/y_or/y_bit_and/y_bit_or!)
    a = 1; b = 0; c = 1; sel = 1;
    #1; clk = 1; #1; clk = 0;

    a = 1; b = 1; c = 0; sel = 0;
    #1; clk = 1; #1; clk = 0;

    // X operand check: must not crash and must not hit known bins
    x_sig = 1'bx;
    if (x_sig && 1'b1)
      rel_hits += 100;
    if (x_sig == 1'b1)
      rel_hits += 100;
    if (x_sig === 1'bx)
      rel_hits++;

    // Short-circuit checks:
    // a=0 && side_fx(1) must NOT call side_fx and must NOT hit BIN_0_1
    a = 0;
    if (a && side_fx(1'b1))
      $fatal(1, "short-circuit && failed");
    if (sc_calls != 0)
      $fatal(1, "sc_calls=%0d expected 0", sc_calls);

    // a=1 || side_fx(0) must NOT call side_fx and must NOT hit BIN_1_0
    a = 1;
    if (!(a || side_fx(1'b0)))
      $fatal(1, "short-circuit || failed");
    if (sc_calls != 0)
      $fatal(1, "sc_calls=%0d expected 0", sc_calls);

    // Function & task relational/equality checks
    if (!fn_eq(4'd3, 4'd3)) $fatal(1, "fn_eq true");
    if (fn_eq(4'd3, 4'd4))  $fatal(1, "fn_eq false");
    tsk_rel(4'd2, 4'd5);
    tsk_rel(4'd7, 4'd1);

    // While & for loops
    i = 0;
    while (i < 3) begin
      loop_hits++;
      i++;
    end
    for (int j = 0; j < 2; j++) begin
      loop_hits++;
    end

    // Case selector expression
    case (a && b)
      1'b1: case_hits++;
      1'b0: case_hits--;
    endcase

    // Package function & class method
    p_res = expr_pkg::pkg_and_fn(1'b1, 1'b1);
    c_res = cls.cls_or_fn(1'b0, 1'b0);
    if (!p_res || c_res)
      $fatal(1, "pkg/cls mismatch");

    // Suppress unused warnings
    if (rel_hits == 999 && case_hits == 999 && loop_hits == 999
        && net_decl_and === 1'bz && comb_out === 1'bz && ff_out === 1'bz
        && y_and === 1'bz && y_or === 1'bz && y_xor === 1'bz
        && y_xnor === 1'bz && y_bit_and === 1'bz && y_bit_or === 1'bz
        && y_not === 1'bz && y_tern === 1'bz && y_mask === 8'bz)
      $display("unreachable");

    $display("PASSED");
  end
endmodule
