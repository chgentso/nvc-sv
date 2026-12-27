// Test IEEE-754 real x - x (NaN/Inf) and signed-zero identity folding
module mir_real_sub_nan1;
  function automatic real self_sub(input real x);
    return x - x;
  endfunction

  function automatic real add_pos0(input real x);
    return x + 0.0;
  endfunction

  function automatic real pos0_sub(input real x);
    return 0.0 - x;
  endfunction

  function automatic real sub_neg0(input real x);
    return x - (-0.0);
  endfunction

  initial begin
    real inf, nan, r, pos0, neg0;
    pos0 = 0.0;
    neg0 = -0.0;
    inf = 1.0 / pos0;
    nan = self_sub(inf);
    if (nan == nan) $fatal(1, "inf - inf should be NaN");
    r = self_sub(nan);
    if (r == r) $fatal(1, "nan - nan should be NaN");
    r = add_pos0(neg0);
    if ($realtobits(r) !== 64'h0000_0000_0000_0000)
      $fatal(1, "(-0.0) + (+0.0) bits=%h", $realtobits(r));
    r = pos0_sub(pos0);
    if ($realtobits(r) !== 64'h0000_0000_0000_0000)
      $fatal(1, "(+0.0) - (+0.0) bits=%h", $realtobits(r));
    r = sub_neg0(neg0);
    if ($realtobits(r) !== 64'h0000_0000_0000_0000)
      $fatal(1, "(-0.0) - (-0.0) bits=%h", $realtobits(r));
    $display("PASSED");
  end
endmodule
