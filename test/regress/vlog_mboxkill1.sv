// A process killed while blocked in get of a mailbox no longer counts
// among the waiting getters: num and try_get see every message
module vlog_mboxkill1;
  mailbox #(int) mb = new;
  int v, r;

  task automatic getter();
    int x;
    mb.get(x);
    $fatal(1, "killed getter got %0d", x);
  endtask

  initial begin
    fork
      getter();
    join_none
    #1;
    disable fork;          // The getter is blocked in get
    #1;
    mb.put(1);
    mb.put(2);
    $display("num %0d", mb.num());
    r = mb.try_get(v);
    $display("try_get %0d %0d", r, v);
    r = mb.try_get(v);
    $display("try_get %0d %0d", r, v);
    r = mb.try_get(v);
    $display("try_get %0d", r);

    // Killed after it was woken but before it ran again
    fork
      getter();
    join_none
    #1;
    mb.put(3);
    disable fork;
    #1;
    $display("num %0d", mb.num());
    r = mb.try_get(v);
    $display("try_get %0d %0d", r, v);

    // A getter that is not killed still takes the message put for it
    fork
      begin
        int x;
        mb.get(x);
        $display("got %0d", x);
      end
    join_none
    #1;
    mb.put(4);
    $display("num %0d", mb.num());
    #1;
    $display("num %0d", mb.num());
    $display("PASSED");
  end
endmodule
