// Check that disabling a named block inside a constant function works
// cleanly during analysis/elaboration folding and at runtime.

module vlog_constfunc_disable1;
  function automatic integer calc_step(input integer v);
    calc_step = v + 10;
  endfunction

  // Early disable exits the named block and skips the do-while condition
  // and any side effects inside it.
  function automatic integer do_while_exit(input bit abort);
    integer iter;
    iter = 0;
    do_while_exit = 42;
    begin : loop_blk
      do begin
        iter = iter + 1;
        if (abort)
          disable loop_blk;
      end while (iter++ < 4);
      do_while_exit = calc_step(iter);
    end
  endfunction

  // Side effect purely inside the do-while condition must not execute
  // when disable leaves the enclosing named block first.
  function automatic integer do_while_cond_skip(input bit abort);
    integer k;
    k = 3;
    begin : cond_blk
      do begin
        if (abort)
          disable cond_blk;
      end while (++k < 8);
    end
    do_while_cond_skip = k;
  endfunction

  // Nested named blocks: disabling the inner block resumes inside the
  // outer block, while disabling the outer block skips both remainders.
  function automatic integer nested_blocks(input integer mode);
    integer acc;
    acc = 1;
    begin : outer_blk
      acc = acc + 2;
      begin : inner_blk
        acc = acc + 4;
        if (mode == 1)
          disable inner_blk;
        if (mode == 2)
          disable outer_blk;
        acc = acc + 8;
      end
      acc = acc + 16;
    end
    nested_blocks = acc;
  endfunction

  // Disable from inside a for loop nested in a named block.
  function automatic integer for_exit(input integer limit);
    integer idx;
    integer total;
    total = 0;
    begin : sum_blk
      for (idx = 0; idx < 6; idx = idx + 1) begin
        if (idx == limit)
          disable sum_blk;
        total = total + idx;
      end
      total = total + 100;
    end
    for_exit = total;
  endfunction

  parameter  integer P_ABORT    = do_while_exit(1'b1);
  localparam integer LP_RUN     = do_while_exit(1'b0);
  localparam integer LP_CSKIP   = do_while_cond_skip(1'b1);
  localparam integer LP_CNORM   = do_while_cond_skip(1'b0);
  localparam integer LP_NEST0   = nested_blocks(0);
  localparam integer LP_NEST1   = nested_blocks(1);
  localparam integer LP_NEST2   = nested_blocks(2);
  localparam integer LP_FOR_CUT = for_exit(4);
  localparam integer LP_FOR_ALL = for_exit(9);

  // Use constant function result as a packed vector width.
  localparam integer W = for_exit(4); // 0+1+2+3 = 6
  logic [W-1:0] vec;

  // Module-scope variable initializer evaluated without an active process.
  integer init_val = do_while_cond_skip(1'b1);

  bit rt_abort;
  integer rt_mode;
  integer rt_lim;

  initial begin
    if (P_ABORT !== 42)
      $fatal(1, "P_ABORT=%0d expected 42", P_ABORT);
    if (LP_RUN !== 16)
      $fatal(1, "LP_RUN=%0d expected 16", LP_RUN);
    if (LP_CSKIP !== 3)
      $fatal(1, "LP_CSKIP=%0d expected 3", LP_CSKIP);
    if (LP_CNORM !== 8)
      $fatal(1, "LP_CNORM=%0d expected 8", LP_CNORM);
    if (LP_NEST0 !== 31)
      $fatal(1, "LP_NEST0=%0d expected 31", LP_NEST0);
    if (LP_NEST1 !== 23)
      $fatal(1, "LP_NEST1=%0d expected 23", LP_NEST1);
    if (LP_NEST2 !== 7)
      $fatal(1, "LP_NEST2=%0d expected 7", LP_NEST2);
    if (LP_FOR_CUT !== 6)
      $fatal(1, "LP_FOR_CUT=%0d expected 6", LP_FOR_CUT);
    if (LP_FOR_ALL !== 115)
      $fatal(1, "LP_FOR_ALL=%0d expected 115", LP_FOR_ALL);
    if ($bits(vec) !== 6)
      $fatal(1, "bits(vec)=%0d expected 6", $bits(vec));
    if (init_val !== 3)
      $fatal(1, "init_val=%0d expected 3", init_val);

    rt_abort = 1'b1;
    if (do_while_exit(rt_abort) !== 42)
      $fatal(1, "rt do_while_exit(1)=%0d", do_while_exit(rt_abort));
    if (do_while_cond_skip(rt_abort) !== 3)
      $fatal(1, "rt do_while_cond_skip(1)=%0d", do_while_cond_skip(rt_abort));

    rt_abort = 1'b0;
    if (do_while_exit(rt_abort) !== 16)
      $fatal(1, "rt do_while_exit(0)=%0d", do_while_exit(rt_abort));
    if (do_while_cond_skip(rt_abort) !== 8)
      $fatal(1, "rt do_while_cond_skip(0)=%0d", do_while_cond_skip(rt_abort));

    rt_mode = 1;
    if (nested_blocks(rt_mode) !== 23)
      $fatal(1, "rt nested_blocks(1)=%0d", nested_blocks(rt_mode));
    rt_mode = 2;
    if (nested_blocks(rt_mode) !== 7)
      $fatal(1, "rt nested_blocks(2)=%0d", nested_blocks(rt_mode));

    rt_lim = 4;
    if (for_exit(rt_lim) !== 6)
      $fatal(1, "rt for_exit(4)=%0d", for_exit(rt_lim));

    $display("PASSED");
  end
endmodule
