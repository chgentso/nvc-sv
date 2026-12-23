// %l / %L library binding format specifier (IEEE 1800-2017 21.2.1.1) and
// %x / %h hex formatting on string variables.
module vlog_fmt_lib1_sub;
  initial begin
    automatic string s;
    s = $sformatf("sub=%l/%L");
    if (s != "sub=work.vlog_fmt_lib1_sub/work.vlog_fmt_lib1_sub")
      $fatal(1, "FAIL sub %%l: '%s'", s);
  end
endmodule

module vlog_fmt_lib1;
  vlog_fmt_lib1_sub u_sub();

  initial begin
    automatic string s;
    automatic string msg = "hello";

    $swrite(s, "lib=%l");
    if (s != "lib=work.vlog_fmt_lib1")
      $fatal(1, "FAIL top %%l: '%s'", s);

    s = $sformatf("%x", msg);
    if (s != "68656c6c6f")
      $fatal(1, "FAIL string %%x: '%s'", s);

    s = $sformatf("%h", msg);
    if (s != "68656c6c6f")
      $fatal(1, "FAIL string %%h: '%s'", s);

    #1;
    $display("PASSED");
  end
endmodule
