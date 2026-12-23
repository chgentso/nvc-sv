// Test hierarchical references to static function formal input arguments
// (scalar, dynamic array, and queue) persisting across calls (IEEE 1800-2017 23.6).
module vlog_static_func_port1;
  function int mut_da(input int a[]);
    int n;
    n = a.size();
    a[0] = a[0] + 50;
    return n;
  endfunction

  function int mut_q(input int q[$]);
    int n;
    n = q.size();
    q[0] = q[0] + 10;
    q.push_back(99);
    return n;
  endfunction

  function int mut_scalar(input int x);
    x = x + 7;
    return x;
  endfunction

  function void mut_void(input int v);
    v = v * 3;
  endfunction

  int da1[], da2[];
  int q1[$], q2[$];

  initial begin
    da1 = new[3]; da1[0] = 1;
    da2 = new[2]; da2[0] = 5;
    if (mut_da(da1) != 3) $fatal(1, "da1 ret");
    if (mut_da(da2) != 2) $fatal(1, "da2 ret");
    if (da1[0] != 1 || da2[0] != 5) $fatal(1, "caller da modified");
    if (mut_da.a.size() != 2 || mut_da.a[0] != 55)
      $fatal(1, "mut_da.a mismatch: size=%0d [0]=%0d", mut_da.a.size(), mut_da.a[0]);

    q1 = {1, 2, 3};
    q2 = {20, 30};
    if (mut_q(q1) != 3) $fatal(1, "q1 ret");
    if (mut_q(q2) != 2) $fatal(1, "q2 ret");
    if (q1.size() != 3 || q2.size() != 2 || q2[0] != 20) $fatal(1, "caller q modified");
    if (mut_q.q.size() != 3 || mut_q.q[0] != 30 || mut_q.q[2] != 99)
      $fatal(1, "mut_q.q mismatch");

    if (mut_scalar(10) != 17) $fatal(1, "scalar ret");
    if (mut_scalar.x != 17) $fatal(1, "mut_scalar.x=%0d", mut_scalar.x);

    mut_void(6);
    if (mut_void.v != 18) $fatal(1, "mut_void.v=%0d", mut_void.v);

    $display("PASSED");
  end
endmodule
