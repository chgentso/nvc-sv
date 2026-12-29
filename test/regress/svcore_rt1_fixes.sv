// Equal-bound indexed part-select (+: / -:) and signed expressions in shift counts.
module svcore_rt1_fixes;
  logic [0:0] a;
  logic [5:5] b;
  logic [1:0] r_pos, r_neg, r_dpos, r_dneg, b_pos, b_neg;
  logic [0:0] w_pos, w_neg;
  int idx0, idx5;

  logic [15:0] base;
  logic signed [7:0] sn;
  logic signed [3:0] s4;
  logic signed [7:0] s8b;
  logic [15:0] sh_ar, sh_div, sh_mod, sh_mix, sh_rl, sh_ra;
  logic signed [15:0] sbase;

  always_comb begin
    r_pos  = a[0 +: 2];
    r_neg  = a[0 -: 2];
    r_dpos = a[idx0 +: 2];
    r_dneg = a[idx0 -: 2];
    b_pos  = b[idx5 +: 2];
    b_neg  = b[idx5 -: 2];

    sh_ar  = base << ((sn >>> 1) + 8'sd6);
    sh_div = base << ((sn / 8'sd2) + 8'sd7);
    sh_mod = base << (((sn + 8'sd1) % 8'sd4) + 8'sd5);
    sh_mix = base << (s4 + s8b);
    sh_rl  = base >> ((sn >>> 1) + 8'sd6);
    sh_ra  = sbase >>> ((sn / 8'sd2) + 8'sd6);
  end

  initial begin
    automatic logic [7:0] u [0:0];
    a = 1'b1;
    b = 1'b1;
    idx0 = 0;
    idx5 = 5;
    base = 16'h0008;
    sbase = -16'sd32;
    sn = -8'sd8;
    s4 = -4'sd4;
    s8b = 8'sd6;
    #1;

    if (a[0 +: 1] !== 1'b1) $fatal(1, "a[0+:1]=%b", a[0 +: 1]);
    if (a[0 -: 1] !== 1'b1) $fatal(1, "a[0-:1]=%b", a[0 -: 1]);
    if (r_pos !== 2'bx1) $fatal(1, "r_pos=%b", r_pos);
    if (r_neg !== 2'b1x) $fatal(1, "r_neg=%b", r_neg);
    if (r_dpos !== 2'bx1) $fatal(1, "r_dpos=%b", r_dpos);
    if (r_dneg !== 2'b1x) $fatal(1, "r_dneg=%b", r_dneg);
    if (b_pos !== 2'bx1) $fatal(1, "b_pos=%b", b_pos);
    if (b_neg !== 2'b1x) $fatal(1, "b_neg=%b", b_neg);

    // Equal-bound indexed part-select writes
    w_pos = 1'b0;
    w_pos[0 +: 2] = 2'b01;
    if (w_pos !== 1'b1) $fatal(1, "w_pos=01 -> %b", w_pos);
    w_pos[0 +: 2] = 2'b10;
    if (w_pos !== 1'b0) $fatal(1, "w_pos=10 -> %b", w_pos);

    w_neg = 1'b0;
    w_neg[0 -: 2] = 2'b10;
    if (w_neg !== 1'b1) $fatal(1, "w_neg=10 -> %b", w_neg);
    w_neg[0 -: 2] = 2'b01;
    if (w_neg !== 1'b0) $fatal(1, "w_neg=01 -> %b", w_neg);

    // Dynamic index equal-bound writes
    w_pos = 1'b0;
    w_pos[idx0 +: 2] = 2'b01;
    if (w_pos !== 1'b1) $fatal(1, "w_pos[idx0+:2]=01 -> %b", w_pos);
    w_neg = 1'b0;
    w_neg[idx0 -: 2] = 2'b10;
    if (w_neg !== 1'b1) $fatal(1, "w_neg[idx0-:2]=10 -> %b", w_neg);

    // Unpacked equal-bound array slice
    u[0 +: 1] = '{8'ha5};
    if (u[0] !== 8'ha5) $fatal(1, "u[0+:1]=%h", u[0]);
    u[0 -: 1] = '{8'h5a};
    if (u[0] !== 8'h5a) $fatal(1, "u[0-:1]=%h", u[0]);

    // Signed expressions in shift counts
    if (sh_ar  !== 16'h0020) $fatal(1, "sh_ar=%h", sh_ar);
    if (sh_div !== 16'h0040) $fatal(1, "sh_div=%h", sh_div);
    if (sh_mod !== 16'h0020) $fatal(1, "sh_mod=%h", sh_mod);
    if (sh_mix !== 16'h0020) $fatal(1, "sh_mix=%h", sh_mix);
    if (sh_rl  !== 16'h0002) $fatal(1, "sh_rl=%h", sh_rl);
    if (sh_ra  !== -16'sd8)  $fatal(1, "sh_ra=%0d", $signed(sh_ra));

    // Also test a = 0 case
    a = 1'b0;
    b = 1'b0;
    #1;
    if (r_pos !== 2'bx0) $fatal(1, "r_pos0=%b", r_pos);
    if (r_neg !== 2'b0x) $fatal(1, "r_neg0=%b", r_neg);
    if (b_pos !== 2'bx0) $fatal(1, "b_pos0=%b", b_pos);
    if (b_neg !== 2'b0x) $fatal(1, "b_neg0=%b", b_neg);

    $display("PASSED");
    $finish;
  end
endmodule
