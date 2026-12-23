module ref_mod (
  ref string s
);
  initial begin
    #1;
    if (s != "seed")
      $fatal(1, "expected seed got %s", s);
    s = $sformatf("%m:%0d", s.len());
  end
endmodule

module vlog_ref_port1;
  string single = "seed";
  string arr[1:0];

  ref_mod u_single (.s(single));
  ref_mod u_arr[1:0] (.s(arr));

  initial begin
    arr[1] = "seed";
    arr[0] = "seed";
    #2;
    if (single != "vlog_ref_port1.u_single:4")
      $fatal(1, "single=%s", single);
    if (arr[1] != "vlog_ref_port1.u_arr[1]:4")
      $fatal(1, "arr[1]=%s", arr[1]);
    if (arr[0] != "vlog_ref_port1.u_arr[0]:4")
      $fatal(1, "arr[0]=%s", arr[0]);
    $display("PASSED");
    $finish;
  end
endmodule
