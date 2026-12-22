// Constant type casts T'(x) where T is a typedef (or nested typedef /
// packed struct) whose width depends on a parameter must defer folding
// until elaboration resolves the parameter width.

module cast_child #(parameter int W = 4, parameter int VAL = 0) (
  output int out_w,
  output int out_val
);
  assign out_w = W;
  assign out_val = VAL;
endmodule

module cast_sub #(parameter int L = 4, parameter logic [15:0] X = 16'h00AB) ();
  localparam int W = L + 2;
  typedef logic [L-1:0]  vec_t;
  typedef logic [W-1:0]  wvec_t;
  typedef vec_t          alias_t;
  typedef struct packed {
    logic [L-1:0] hi;
    logic [3:0]   lo;
  } pair_t;

  // Typed and untyped localparams
  localparam vec_t   P_TYPED  = vec_t'(X);
  localparam         P_IMPLIC = vec_t'(X);
  localparam         P_LIT    = vec_t'(16'hBEEF);
  localparam int     P_INT    = vec_t'(16'hBEEF);
  localparam         P_ZERO   = vec_t'('0);
  localparam         P_ONES   = vec_t'('1);
  localparam         P_WIDE   = wvec_t'('1);
  localparam         P_ALIAS  = alias_t'(16'h5A5A);
  localparam         P_PAIR   = pair_t'(20'hABCDE);

  // Body parameter default using parameter-dependent typedef cast
  parameter int P_DEF = vec_t'(16'h00FF);

  // $bits of an untyped localparam whose value is a deferred T'(x) cast
  localparam int W_IMPLIC = $bits(P_IMPLIC);

  // Packed vector range bound using parameter-dependent typedef cast
  logic [vec_t'(4'd3)-1:0] bound_sig;
  logic [P_IMPLIC-1:0]     implic_sig;

  // Pass folded cast expression as child parameter override
  int child_w, child_val;
  cast_child #(.W($bits(P_IMPLIC)), .VAL(int'(vec_t'(16'h00FF)))) u_child(
    .out_w(child_w),
    .out_val(child_val)
  );

  int errs = 0;

  initial begin
    #1;
    if ($bits(P_TYPED) !== L) begin
      $display("FAIL L=%0d $bits(P_TYPED)=%0d", L, $bits(P_TYPED));
      errs++;
    end
    if ($bits(P_IMPLIC) !== L || W_IMPLIC !== L) begin
      $display("FAIL L=%0d $bits(P_IMPLIC)=%0d W_IMPLIC=%0d", L, $bits(P_IMPLIC), W_IMPLIC);
      errs++;
    end
    if (P_TYPED !== X[L-1:0]) begin
      $display("FAIL L=%0d P_TYPED=%h exp=%h", L, P_TYPED, X[L-1:0]);
      errs++;
    end
    if (P_IMPLIC !== X[L-1:0]) begin
      $display("FAIL L=%0d P_IMPLIC=%h exp=%h", L, P_IMPLIC, X[L-1:0]);
      errs++;
    end
    if ($bits(P_LIT) !== L || P_LIT !== ((16'hBEEF) & ((1 << L) - 1))) begin
      $display("FAIL L=%0d P_LIT=%h(%0d) exp=%h", L, P_LIT, $bits(P_LIT),
               (16'hBEEF) & ((1 << L) - 1));
      errs++;
    end
    if (P_INT !== ((16'hBEEF) & ((1 << L) - 1))) begin
      $display("FAIL L=%0d P_INT=%0d exp=%0d", L, P_INT,
               (16'hBEEF) & ((1 << L) - 1));
      errs++;
    end
    if ($bits(P_ZERO) !== L || P_ZERO !== 0) begin
      $display("FAIL L=%0d P_ZERO=%h(%0d)", L, P_ZERO, $bits(P_ZERO));
      errs++;
    end
    if ($bits(P_ONES) !== L || P_ONES !== ((1 << L) - 1)) begin
      $display("FAIL L=%0d P_ONES=%h(%0d) exp=%h", L, P_ONES, $bits(P_ONES),
               (1 << L) - 1);
      errs++;
    end
    if ($bits(P_WIDE) !== W || P_WIDE !== ((1 << W) - 1)) begin
      $display("FAIL L=%0d P_WIDE=%h(%0d) exp=%h", L, P_WIDE, $bits(P_WIDE),
               (1 << W) - 1);
      errs++;
    end
    if ($bits(P_ALIAS) !== L || P_ALIAS !== ((16'h5A5A) & ((1 << L) - 1))) begin
      $display("FAIL L=%0d P_ALIAS=%h(%0d)", L, P_ALIAS, $bits(P_ALIAS));
      errs++;
    end
    if ($bits(P_PAIR) !== (L + 4) || P_PAIR !== ((20'hABCDE) & ((1 << (L + 4)) - 1))) begin
      $display("FAIL L=%0d P_PAIR=%h(%0d)", L, P_PAIR, $bits(P_PAIR));
      errs++;
    end
    if (P_DEF !== ((16'h00FF) & ((1 << L) - 1))) begin
      $display("FAIL L=%0d P_DEF=%0d", L, P_DEF);
      errs++;
    end
    if ($bits(bound_sig) !== 3) begin
      $display("FAIL L=%0d $bits(bound_sig)=%0d", L, $bits(bound_sig));
      errs++;
    end
    if ($bits(implic_sig) !== X[L-1:0]) begin
      $display("FAIL L=%0d $bits(implic_sig)=%0d exp=%0d", L, $bits(implic_sig), X[L-1:0]);
      errs++;
    end
    if (child_w !== L || child_val !== ((16'h00FF) & ((1 << L) - 1))) begin
      $display("FAIL L=%0d child_w=%0d child_val=%0d", L, child_w, child_val);
      errs++;
    end

    if (errs != 0)
      $fatal(1, "L=%0d had %0d errors", L, errs);
  end
endmodule

module vlog_cast_typedef_param1;
  cast_sub                                 u_def();
  cast_sub #(.L(6),  .X(16'h0005))         u6();
  cast_sub #(.L(8),  .X(16'h0009))         u8();
  cast_sub #(.L(12), .X(16'h0007))         u12();

  initial begin
    #2;
    $display("PASSED");
  end
endmodule
