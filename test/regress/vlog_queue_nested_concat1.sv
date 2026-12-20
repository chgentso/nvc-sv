// Test concatenating a queue of arrays with a single array element
module vlog_queue_nested_concat1;
  class base;
    int id;
  endclass
  class sub extends base;
  endclass

  initial begin
    base bqq[$][$];
    sub sq[$];
    automatic sub s = new;
    int qq[$][$];
    automatic int fa[2] = '{10, 20};

    s.id = 42;
    sq.push_back(s);
    bqq = {bqq, sq};
    if (bqq.size() != 1 || bqq[0].size() != 1 || bqq[0][0].id != 42)
      $fatal(1, "class q-of-q");

    qq = {qq, fa};
    if (qq.size() != 1 || qq[0].size() != 2 || qq[0][0] != 10 || qq[0][1] != 20)
      $fatal(1, "int q-of-q");

    begin
      string sq2[$];
      sq2 = {"a", "b"};
      sq2 = {sq2, sq2};
      if (sq2.size() != 4 || sq2[2] != "a" || sq2[3] != "b")
        $fatal(1, "string q concat");
    end

    $display("PASSED");
  end
endmodule
