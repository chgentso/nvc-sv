// Regression test for O(1) sv_group_t tracking with pinned forked children:
// Repeatedly executes the isolation-fork idiom with a signal-driving child
// (triggering proc_pin_forever so sv_all_groups grows over simulation) and
// verifies both linear runtime and concurrent named-fork external disable.
`timescale 1ns/1ns
module svfork_perf_pin;
  logic [31:0] sig = 0;
  int bad = 0;
  int done_cnt = 0;
  int concurrent_bad = 0;
  int gc_hit = 0;
  int auto_gc_hit = 0;

  task automatic run_concurrent();
    fork : conc_f
      begin
        #50;
        concurrent_bad++;
      end
      begin
        #60;
        concurrent_bad++;
      end
    join
  endtask

  task automatic auto_fork_gc1(int mode);
    fork : f_auto_gc1
      begin
        if (mode == 0) begin
          fork
            begin
              #10;
              auto_gc_hit++;
            end
          join_none
        end
        else begin
          #2;
          disable f_auto_gc1;
        end
      end
    join
  endtask

  initial begin
    for (int i = 1; i <= 5000; i++) begin
      fork : iso
        begin
          fork
            begin
              #1;
              sig <= i;
            end
            begin
              #100;
              bad++;
            end
          join_any
          disable fork;
        end
      join
      done_cnt++;
    end

    #1;
    if (sig !== 32'd5000 || done_cnt !== 5000 || bad !== 0)
      $fatal(1, "isolation loop failed: sig=%0d done=%0d bad=%0d",
             sig, done_cnt, bad);

    // Concurrent named-fork external disable must stop all active invocations
    fork
      begin run_concurrent(); end
      begin run_concurrent(); end
      begin
        #5;
        disable conc_f;
      end
    join

    #100;
    if (concurrent_bad !== 0)
      $fatal(1, "concurrent disable failed: concurrent_bad=%0d", concurrent_bad);

    // 1-branch named fork whose direct branch finished and joined while
    // leaving a live join_none grandchild: external disable must still kill it
    fork : f_gc
      begin
        fork
          begin
            #10;
            gc_hit++;
          end
        join_none
      end
    join
    #2;
    disable f_gc;
    #20;
    if (gc_hit !== 0)
      $fatal(1, "1-branch grandchild disable failed: gc_hit=%0d", gc_hit);

    // Concurrent automatic-task named-fork disable across invocations when
    // invocation 0's 1-branch fork finished and joined with a live join_none
    // grandchild
    fork
      begin auto_fork_gc1(0); end
      begin #1; auto_fork_gc1(1); end
    join
    #20;
    if (auto_gc_hit !== 0)
      $fatal(1, "1-branch auto grandchild disable failed: auto_gc_hit=%0d",
             auto_gc_hit);

    $display("PASSED");
    $finish;
  end
endmodule
