// Regression test for R23-9: fork..join_none capture of automatic fixed-size
// unpacked arrays, scalar output/inout ports, and fixed-size unpacked array
// ports in automatic tasks, automatic functions, and initial blocks.

module r20320_sv_fork_capture;
  int task_sum = 0;
  int func_sum = 0;
  int init_val = 0;
  int lp_sum = 0;
  int fi_child = 0;
  int fo_child1 = 0, fo_child2 = 0;
  int arr_ro_task = 0, arr_mut_task = 0, arr_io_task = 0, arr_out_task = 0;
  int arr_ro_func = 0, arr_mut_func = 0, arr_io_func = 0, arr_out_func = 0;

  task automatic spawn_task(int id);
    int a[4];
    a[0] = id;
    a[1] = id + 10;
    a[2] = id + 20;
    a[3] = id + 30;
    fork
      begin
        #2;
        if (a[0] !== id || a[1] !== id + 10
            || a[2] !== id + 20 || a[3] !== id + 30)
          $fatal(1, "task array mismatch for id=%0d: %0d %0d %0d %0d",
                 id, a[0], a[1], a[2], a[3]);
        task_sum += a[0] + a[1] + a[2] + a[3];
      end
    join_none
  endtask

  function automatic void spawn_func(int id);
    int a[3];
    a[0] = id;
    a[1] = id + 1;
    a[2] = id + 2;
    fork
      begin
        #1;
        if (a[0] !== id || a[1] !== id + 1 || a[2] !== id + 2)
          $fatal(1, "func array mismatch for id=%0d: %0d %0d %0d",
                 id, a[0], a[1], a[2]);
        func_sum += a[0] + a[1] + a[2];
      end
    join_none
  endfunction

  // BUG-6: escaping scalar inout/output ports of automatic functions
  function automatic void f_inout(inout int x);
    fork
      begin
        #5;
        fi_child = x;
      end
    join_none
    x = 77;
  endfunction

  function automatic int f_out_ret(output int x, input int mode);
    fork
      begin
        #5;
        if (mode == 1)
          fo_child1 = x;
        else
          fo_child2 = x;
      end
    join_none
    x = 55;
    if (mode == 1)
      return 101;
    x = 66;
    return 202;
  endfunction

  // BUG-7: fixed-size unpacked array ports (input ro, input mut, inout, output)
  // in automatic tasks and automatic functions
  task automatic t_arr_ro(input int a[3]);
    fork
      begin
        #5;
        arr_ro_task += a[0] + a[1] + a[2];
      end
    join_none
  endtask

  task automatic t_arr_mut(input int a[3]);
    fork
      begin
        #5;
        arr_mut_task += a[0] + a[1] + a[2];
      end
    join_none
    a[0] = a[0] + 100;
  endtask

  task automatic t_arr_io(inout int a[3]);
    fork
      begin
        #5;
        arr_io_task += a[0] + a[1] + a[2];
      end
    join_none
    a[1] = a[1] + 50;
  endtask

  task automatic t_arr_out(output int a[3]);
    fork
      begin
        #5;
        arr_out_task += a[0] + a[1] + a[2];
      end
    join_none
    a[0] = 11; a[1] = 22; a[2] = 33;
  endtask

  function automatic void f_arr_ro(input int a[3]);
    fork
      begin
        #5;
        arr_ro_func += a[0] + a[1] + a[2];
      end
    join_none
  endfunction

  function automatic void f_arr_mut(input int a[3]);
    fork
      begin
        #5;
        arr_mut_func += a[0] + a[1] + a[2];
      end
    join_none
    a[0] = a[0] + 200;
  endfunction

  function automatic void f_arr_io(inout int a[3]);
    fork
      begin
        #5;
        arr_io_func += a[0] + a[1] + a[2];
      end
    join_none
    a[2] = a[2] + 60;
  endfunction

  function automatic void f_arr_out(output int a[3], input int early);
    fork
      begin
        #5;
        arr_out_func += a[0] + a[1] + a[2];
      end
    join_none
    a[0] = 4; a[1] = 5; a[2] = 6;
    if (early)
      return;
    a[0] = 40;
  endfunction

  function automatic int stack_churn(int n);
    int junk[16];
    int s = 0;
    for (int i = 0; i < 16; i++) begin
      junk[i] = n ^ (i * 32'h55aa_55aa);
      s += junk[i];
    end
    return s;
  endfunction

  task automatic outer_caller();
    int lx = 42;
    int ox1 = 0, ox2 = 0;
    int r1, r2;
    int a1[3], a2[3], a3[3], a4[3];
    int b1[3], b2[3], b3[3], b4[3];

    f_inout(lx);
    if (lx !== 77)
      $fatal(1, "f_inout caller copy-back mismatch: %0d", lx);

    r1 = f_out_ret(ox1, 1);
    r2 = f_out_ret(ox2, 2);
    if (r1 !== 101 || ox1 !== 55 || r2 !== 202 || ox2 !== 66)
      $fatal(1, "f_out_ret mismatch: r1=%0d ox1=%0d r2=%0d ox2=%0d",
             r1, ox1, r2, ox2);

    a1[0] = 1; a1[1] = 2; a1[2] = 3;
    a2[0] = 10; a2[1] = 20; a2[2] = 30;
    a3[0] = 7; a3[1] = 8; a3[2] = 9;
    t_arr_ro(a1);
    t_arr_mut(a2);
    t_arr_io(a3);
    t_arr_out(a4);
    if (a2[0] !== 10)
      $fatal(1, "t_arr_mut modified caller input: %0d", a2[0]);
    if (a3[0] !== 7 || a3[1] !== 58 || a3[2] !== 9)
      $fatal(1, "t_arr_io copy-back mismatch: %0d %0d %0d", a3[0], a3[1], a3[2]);
    if (a4[0] !== 11 || a4[1] !== 22 || a4[2] !== 33)
      $fatal(1, "t_arr_out copy-back mismatch: %0d %0d %0d", a4[0], a4[1], a4[2]);

    b1[0] = 2; b1[1] = 3; b1[2] = 4;
    b2[0] = 5; b2[1] = 6; b2[2] = 7;
    b3[0] = 8; b3[1] = 9; b3[2] = 10;
    f_arr_ro(b1);
    f_arr_mut(b2);
    f_arr_io(b3);
    f_arr_out(b4, 1);
    if (b2[0] !== 5)
      $fatal(1, "f_arr_mut modified caller input: %0d", b2[0]);
    if (b3[0] !== 8 || b3[1] !== 9 || b3[2] !== 70)
      $fatal(1, "f_arr_io copy-back mismatch: %0d %0d %0d", b3[0], b3[1], b3[2]);
    if (b4[0] !== 4 || b4[1] !== 5 || b4[2] !== 6)
      $fatal(1, "f_arr_out copy-back mismatch: %0d %0d %0d", b4[0], b4[1], b4[2]);
  endtask

  initial begin
    automatic int churn = 0;
    begin
      automatic int a[4];
      localparam int LUT[4] = '{1, 2, 3, 4};
      a[0] = 7; a[1] = 8; a[2] = 9; a[3] = 10;
      fork
        begin
          #1;
          init_val = a[0] + a[1] + a[2] + a[3];
          lp_sum = LUT[0] + LUT[1] + LUT[2] + LUT[3];
        end
      join_none
    end

    spawn_task(1);
    spawn_task(5);
    spawn_func(7);
    spawn_func(20);
    outer_caller();

    // Overwrite stack memory before forked children wake at #5
    for (int k = 0; k < 20; k++)
      churn += stack_churn(k);

    #10;
    // task_sum: (1+11+21+31) + (5+15+25+35) = 64 + 80 = 144
    // func_sum: (7+8+9) + (20+21+22) = 24 + 63 = 87
    // init_val: 7+8+9+10 = 34; lp_sum: 1+2+3+4 = 10
    if (task_sum !== 144 || func_sum !== 87
        || init_val !== 34 || lp_sum !== 10)
      $fatal(1, "capture mismatch: task=%0d func=%0d init=%0d lp=%0d",
             task_sum, func_sum, init_val, lp_sum);

    if (fi_child !== 77 || fo_child1 !== 55 || fo_child2 !== 66)
      $fatal(1, "func scalar port escape mismatch: fi=%0d fo1=%0d fo2=%0d",
             fi_child, fo_child1, fo_child2);

    // t_arr_ro: 1+2+3=6, t_arr_mut: 110+20+30=160, t_arr_io: 7+58+9=74, t_arr_out: 11+22+33=66
    // f_arr_ro: 2+3+4=9, f_arr_mut: 205+6+7=218, f_arr_io: 8+9+70=87, f_arr_out: 4+5+6=15
    if (arr_ro_task !== 6 || arr_mut_task !== 160
        || arr_io_task !== 74 || arr_out_task !== 66
        || arr_ro_func !== 9 || arr_mut_func !== 218
        || arr_io_func !== 87 || arr_out_func !== 15)
      $fatal(1, "array port escape mismatch: t=(%0d,%0d,%0d,%0d) f=(%0d,%0d,%0d,%0d)",
             arr_ro_task, arr_mut_task, arr_io_task, arr_out_task,
             arr_ro_func, arr_mut_func, arr_io_func, arr_out_func);

    $display("PASSED");
    $finish;
  end
endmodule
