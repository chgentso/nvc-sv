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

    $display("PASSED");
    $finish;
  end
endmodule
