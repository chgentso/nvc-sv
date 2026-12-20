// disable of a named block, task, or named fork stops waiters in semaphore::get
// and mailbox::get and gives back their ticket/place (IEEE 1800-2017 9.6.2)
module vlog_disable_sync1;
  semaphore s1 = new(0);
  semaphore s2 = new(0);
  mailbox #(int) m1 = new();
  mailbox #(int) m2 = new();

  int bad = 0;
  int got = 0;
  int ok_s1 = 0, ok_s2 = 0, ok_m1 = 0, ok_m2 = 0;
  int grand_ran = 0;

  task automatic wait_sem_task(semaphore s);
    s.get(1);
    bad++;
  endtask

  task automatic wait_mbx_task(mailbox #(int) m);
    int v;
    m.get(v);
    bad++;
  endtask

  initial begin
    // 1. Named block waiting in semaphore::get (oldest waiter)
    begin : sem_blk
      s1.get(1);
      bad++;
    end
  end

  initial begin
    // 2. Named block waiting in mailbox::get
    int v;
    begin : mbx_blk
      m1.get(v);
      bad++;
    end
  end

  initial begin
    // 3. Task waiting in semaphore::get
    wait_sem_task(s2);
  end

  initial begin
    // 4. Task waiting in mailbox::get
    wait_mbx_task(m2);
  end

  initial begin
    // 5. Named fork with grandchild waiting in semaphore::get
    fork : f_grp
      begin
        fork
          begin
            s1.get(1);
            grand_ran++;
          end
        join_none
        #100;
        bad++;
      end
    join_none

    #1;
    disable sem_blk;
    disable mbx_blk;
    disable wait_sem_task;
    disable wait_mbx_task;
    disable f_grp;

    #1;
    // Both semaphores must accept put + try_get (no leaked ticket)
    s1.put(1);
    if (s1.try_get(1) == 1) ok_s1 = 1;
    s2.put(1);
    if (s2.try_get(1) == 1) ok_s2 = 1;

    // Both mailboxes must expose put messages to num() and try_get()
    m1.put(42);
    if (m1.num() == 1 && m1.try_get(got) == 1 && got == 42) ok_m1 = 1;
    m2.put(99);
    if (m2.num() == 1 && m2.try_get(got) == 1 && got == 99) ok_m2 = 1;

    #10;
    if (bad == 0 && grand_ran == 0 && ok_s1 && ok_s2 && ok_m1 && ok_m2)
      $display("PASSED");
    else
      $display("FAILED bad=%0d grand=%0d s1=%0d s2=%0d m1=%0d m2=%0d",
               bad, grand_ran, ok_s1, ok_s2, ok_m1, ok_m2);
  end
endmodule
