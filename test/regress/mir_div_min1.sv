// Test INT64_MIN / -1 and INT32_MIN / -1 constant-fold paths do not SIGFPE
module mir_div_min1;
  initial begin
    int i_min, i_neg1, i_q;
    longint l_min, l_neg1, l_q;
    i_min = 32'sh8000_0000;
    i_neg1 = -1;
    i_q = i_min / i_neg1;
    l_min = 64'sh8000_0000_0000_0000;
    l_neg1 = -64'sd1;
    l_q = l_min / l_neg1;
    if (i_q !== 32'sh8000_0000) $fatal(1, "i_q=%h", i_q);
    if (l_q !== 64'sh8000_0000_0000_0000) $fatal(1, "l_q=%h", l_q);
    $display("PASSED");
  end
endmodule
