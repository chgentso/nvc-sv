// A string used as a condition is true when it is not empty
module sv_string_cond1;
  string e = "";
  string s = "abc";
  int n = 0;
  initial begin
    if (e) n += 1;
    if (s) n += 2;
    n += e ? 100 : 0;
    n += s ? 10 : 0;
    while (e) n += 1000;
    e = "x";
    if (e) n += 4;
    if (n != 16) begin
      $display("FAILED: n=%0d", n);
      $fatal(1);
    end
    $display("PASSED");
  end
endmodule
