// Test signedness of $ in queue slice bounds
module vlog_queue_dollar_sign1;
  int q[$] = '{10, 20, 30, 40};
  int s[$];
  initial begin
    s = q[1:$-1];
    if (s.size() != 2 || s[0] != 20 || s[1] != 30) $fatal(1, "slice");
    s = q[$-2:$];
    if (s.size() != 3 || s[0] != 20 || s[2] != 40) $fatal(1, "slice2");
    $display("PASSED");
  end
endmodule
