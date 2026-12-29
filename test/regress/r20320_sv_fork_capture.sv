// Regression test for R23-9: fork..join_none capture of automatic fixed-size
// unpacked arrays in automatic tasks, automatic functions, and initial blocks.

module r20320_sv_fork_capture;
  int task_sum = 0;
  int func_sum = 0;
  int init_val = 0;
  int lp_sum = 0;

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

  initial begin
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

    #5;
    // task_sum: (1+11+21+31) + (5+15+25+35) = 64 + 80 = 144
    // func_sum: (7+8+9) + (20+21+22) = 24 + 63 = 87
    // init_val: 7+8+9+10 = 34; lp_sum: 1+2+3+4 = 10
    if (task_sum !== 144 || func_sum !== 87
        || init_val !== 34 || lp_sum !== 10)
      $fatal(1, "capture mismatch: task=%0d func=%0d init=%0d lp=%0d",
             task_sum, func_sum, init_val, lp_sum);

    $display("PASSED");
    $finish;
  end
endmodule
