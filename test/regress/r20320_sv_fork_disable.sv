// Regression test for R23-4, R23-8, and R23-10:
// - R23-4: named-block disable terminates processes blocked in fork..join,
//          fork..join_any, and wait fork.
// - R23-8: killing a parent process inside a named fork..join detaches/frees
//          the fork group cleanly with no dangling parent pointer UAF.
// - R23-10: disabling a named block or task kills fork..join_none children
//           spawned inside it.

module r20320_sv_fork_disable;
  int bad = 0;
  int gc_hit = 0;
  int auto_gc_hit = 0;
  event ev;

  task automatic auto_fork_gc(int mode);
    fork : f_auto_gc
      begin
        if (mode == 0) begin
          fork
            begin #10; auto_gc_hit = 1; end
          join_none
        end
        else begin
          #2;
          disable f_auto_gc;
        end
      end
      begin
        #20;
        bad++;
      end
    join
  endtask

  task automatic task_with_join_none();
    fork
      begin
        #10;
        bad++;
      end
    join_none
    #20;
    bad++;
  endtask

  task automatic uaf_worker(int mode);
    if (mode == 0) begin
      fork : named_f
        begin @ev; bad++; end
        begin @ev; bad++; end
      join
    end
    else begin
      disable named_f;
    end
  endtask

  // R23-4A: external disable of named block blocked in fork..join
  initial begin : blk_join
    fork
      begin #10; bad++; end
    join
    bad++;
  end

  // R23-4A2: external disable of named block blocked in fork..join_any
  initial begin : blk_join_any
    fork
      begin #10; bad++; end
      begin #15; bad++; end
    join_any
    bad++;
  end

  // R23-4B: child disables enclosing named block while parent is in wait fork
  initial begin : blk_wait_fork
    fork
      begin #1; disable blk_wait_fork; end
      begin #10; bad++; end
    join_none
    wait fork;
    bad++;
  end

  initial begin
    process p;

    // Trigger R23-4A / R23-4A2 disables at t=2
    #2;
    disable blk_join;
    disable blk_join_any;

    // R23-10A: external disable of named task kills its join_none children
    fork
      begin task_with_join_none(); end
    join_none
    #1 disable task_with_join_none;

    // R23-10B: external disable of nested named block kills its join_none children
    fork
      begin
        begin : inner_blk
          fork
            begin #10; bad++; end
          join_none
          #20;
          bad++;
        end
      end
      begin
        #1 disable inner_blk;
      end
    join

    // R23-8: kill parent blocked in named fork..join, churn heap, then disable
    fork
      begin
        p = process::self();
        uaf_worker(0);
      end
    join_none
    #1;
    p.kill();
    for (int k = 0; k < 300; k++) begin
      fork begin #0; end join_none
    end
    #1;
    uaf_worker(1);
    -> ev;

    // R23-10C: named-fork disable kills join_none grandchild of already-finished branch
    fork
      begin
        fork : f_gc
          begin
            fork
              begin #10; gc_hit = 1; end
            join_none
          end
          begin
            #20;
            bad++;
          end
        join
      end
      begin
        #2;
        disable f_gc;
      end
    join

    // R23-10D: concurrent automatic task named-fork disable kills grandchild
    // of already-finished branch in another invocation
    fork
      begin auto_fork_gc(0); end
      begin #1; auto_fork_gc(1); end
    join

    // Let any wrongly-surviving children fire
    #30;
    if (bad !== 0 || gc_hit !== 0 || auto_gc_hit !== 0)
      $fatal(1, "fork/disable check failed: bad=%0d gc_hit=%0d auto_gc_hit=%0d",
             bad, gc_hit, auto_gc_hit);

    $display("PASSED");
    $finish;
  end
endmodule
