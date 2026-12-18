// IEEE 1800-2017 6.21 / 9.3.2: automatic and block variables captured by
// fork..join_none / fork..join_any share a GC-boxed lifetime across parent,
// children, and nested forks, regardless of where or how the parent writes.
module vlog_fork_lifetime1;
  int sum_i = 0, sum_j = 0;
  int q_prev[$], q_same[$], q_out[$], q_ref[$], q_qlen[$], q_aasz[$];
  int q_init[$], q_nest[$], q_conc[$];

  task automatic set_out(output int v, input int n);
    v = n;
  endtask

  task automatic set_ref(ref int v, input int n);
    v = n;
  endtask

  task automatic check_task_captures();
    // 1. Loop variable read directly by children -> all see final value 4
    for (int i = 0; i < 4; i++) begin
      fork
        #1 sum_i += i;
      join_none
    end

    // 2. Per-iteration automatic copy inside fork -> each gets its own box (0..3)
    for (int i = 0; i < 4; i++) begin
      fork
        automatic int j = i;
        #1 sum_j += j;
      join_none
    end

    // 3. Parent writes variable before fork in text on a later loop iteration
    begin
      int prev = -1;
      for (int k = 0; k < 3; k++) begin
        prev = k;
        fork
          #2 q_prev.push_back(prev);
        join_none
      end
    end

    // 4. Parent writes on the same source line as the fork
    begin
      int sl = 1;
      fork #2 q_same.push_back(sl); join_none sl = 42;
    end

    // 5. Written through output/ref task args and method calls after fork
    begin
      int vo = 10, vr = 20;
      int mq[$];
      int maa[int];
      mq.push_back(1);
      maa[1] = 100;
      maa[2] = 200;
      fork
        begin
          #2;
          q_out.push_back(vo);
          q_ref.push_back(vr);
          q_qlen.push_back(mq.size());
          q_aasz.push_back(maa.size());
        end
      join_none
      set_out(vo, 77);
      set_ref(vr, 88);
      mq.push_back(2);
      mq.push_back(3);
      maa.delete(1);
    end
  endtask

  task automatic check_nested(int base);
    int x = base;
    fork
      begin
        fork
          #3 q_nest.push_back(x);
        join_none
      end
    join_none
    x = base + 50;
  endtask

  task automatic check_concurrent(int id, int d);
    int local_v = id;
    fork
      begin
        #(d);
        q_conc.push_back(local_v);
      end
    join_none
  endtask

  // 6. Fork directly inside initial (no enclosing subroutine), parent writes after
  initial begin
    int p = 1;
    fork
      #2 q_init.push_back(p);
    join_none
    p = 99;
  end

  // Also test loop variable capture directly inside initial
  initial begin
    int q_iloop[$];
    int q_icopy[$];
    for (int i = 0; i < 3; i++) begin
      fork
        #2 q_iloop.push_back(i);
      join_none
    end
    for (int i = 0; i < 3; i++) begin
      automatic int c = i;
      fork
        #2 q_icopy.push_back(c);
      join_none
    end
    #5;
    if (q_iloop.size() != 3 || q_iloop[0] != 3 || q_iloop[1] != 3 || q_iloop[2] != 3)
      $fatal(1, "q_iloop mismatch: %0d %0d %0d", q_iloop[0], q_iloop[1], q_iloop[2]);
    if (q_icopy.size() != 3 || q_icopy[0] + q_icopy[1] + q_icopy[2] != 3)
      $fatal(1, "q_icopy mismatch: %0d %0d %0d", q_icopy[0], q_icopy[1], q_icopy[2]);
  end

  initial begin
    check_task_captures();
    check_nested(7);
    check_concurrent(11, 4);
    check_concurrent(22, 2);
    #10;
    if (sum_i != 16) $fatal(1, "sum_i=%0d exp=16", sum_i);
    if (sum_j != 6) $fatal(1, "sum_j=%0d exp=6", sum_j);
    if (q_prev.size() != 3 || q_prev[0] != 2 || q_prev[1] != 2 || q_prev[2] != 2)
      $fatal(1, "q_prev mismatch");
    if (q_same.size() != 1 || q_same[0] != 42)
      $fatal(1, "q_same mismatch: %0d", q_same[0]);
    if (q_out.size() != 1 || q_out[0] != 77)
      $fatal(1, "q_out mismatch: %0d", q_out[0]);
    if (q_ref.size() != 1 || q_ref[0] != 88)
      $fatal(1, "q_ref mismatch: %0d", q_ref[0]);
    if (q_qlen.size() != 1 || q_qlen[0] != 3)
      $fatal(1, "q_qlen mismatch: %0d", q_qlen[0]);
    if (q_aasz.size() != 1 || q_aasz[0] != 1)
      $fatal(1, "q_aasz mismatch: %0d", q_aasz[0]);
    if (q_init.size() != 1 || q_init[0] != 99)
      $fatal(1, "q_init mismatch: %0d", q_init[0]);
    if (q_nest.size() != 1 || q_nest[0] != 57)
      $fatal(1, "q_nest mismatch: %0d", q_nest[0]);
    if (q_conc.size() != 2 || q_conc[0] != 22 || q_conc[1] != 11)
      $fatal(1, "q_conc mismatch: %0d %0d", q_conc[0], q_conc[1]);
    $display("PASSED");
    $finish;
  end
endmodule
