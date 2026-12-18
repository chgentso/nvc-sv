// A process killed while blocked in get of a semaphore gives up its place
// in the queue of waiting requests: the requests behind it are served
module vlog_sem_kill1;
  semaphore s;
  process p0, p1, p2, p3;

  task automatic getter(int i, int n);
    case (i)
      0: p0 = process::self();
      1: p1 = process::self();
      2: p2 = process::self();
      3: p3 = process::self();
    endcase
    s.get(n);
    $display("%0t: getter %0d got %0d", $time, i, n);
  endtask

  task automatic start(int i, int n);
    fork
      getter(i, n);
    join_none
    #1;
  endtask

  initial begin
    // The oldest request is killed
    s = new(0);
    start(0, 1);
    start(1, 1);
    p0.kill();
    s.put(1);
    #1;

    // A request in the middle is killed
    s = new(0);
    start(0, 1);
    start(1, 1);
    start(2, 1);
    p1.kill();
    s.put(1);
    #1;
    s.put(1);
    #1;

    // Several are killed in any order, with several keys
    s = new(0);
    start(0, 2);
    start(1, 1);
    start(2, 3);
    start(3, 1);
    p2.kill();
    p0.kill();
    p1.kill();
    s.put(1);
    #1;
    s.put(2);
    $display("%0t: try_get %0d", $time, s.try_get(2));

    // Every waiting request is stopped by disable fork
    s = new(0);
    start(0, 1);
    start(1, 2);
    start(2, 1);
    disable fork;
    s.put(1);
    $display("%0t: try_get %0d", $time, s.try_get(1));

    // Killed after a put woke it but before it ran again
    s = new(0);
    start(0, 1);
    start(1, 1);
    s.put(1);
    p0.kill();
    #1;

    // The oldest is killed while it waits for more keys than there are
    s = new(1);
    start(0, 2);
    start(1, 2);
    p0.kill();
    s.put(1);
    #1;
    s.put(1);
    $display("%0t: try_get %0d", $time, s.try_get(1));

    $display("PASSED");
  end
endmodule
