// IEEE 1800-2017 18.4: randomize() resizes a rand dynamic array or queue
// of class handles whose size is constrained.  It does not construct
// objects: the handles up to the new size are kept, new elements are null
// and the members of the objects in the array are randomized.
module vlog_crv_objsize2;
  class item;
    rand bit [3:0] v;
    constraint cv { v < 10; }
  endclass

  class holder;
    rand item items[];
    rand item q[$];
    rand item fixed[];
    rand bit [2:0] n;
    constraint c1 { items.size() == n; n inside {[1:5]}; }
    constraint c2 { foreach (items[i]) if (items[i] != null) items[i].v == i; }
    constraint c3 { q.size() < 2; foreach (q[i]) if (q[i] != null) q[i].v == 9; }
  endclass

  class parent;
    rand holder h = new;
    constraint cp { h.items.size() == 4; }
  endclass

  int errors = 0;

  task check(holder h, int old);
    if (h.items.size() != h.n) begin
      $display("size %0d n %0d", h.items.size(), h.n);
      errors++;
    end
    foreach (h.items[i]) begin
      if (i < old && (h.items[i] == null || h.items[i].v != i)) begin
        $display("kept %0d", i);
        errors++;
      end
      if (i >= old && h.items[i] != null) begin
        $display("new %0d not null", i);
        errors++;
      end
    end
  endtask

  initial begin
    static holder h = new;
    static parent p = new;
    int old;
    h.items = new[3];
    foreach (h.items[i]) h.items[i] = new;
    for (int i = 0; i < 3; i++) begin automatic item it = new; h.q.push_back(it); end
    h.fixed = new[2];
    foreach (h.fixed[i]) h.fixed[i] = new;
    for (int k = 0; k < 20; k++) begin
      old = h.items.size();
      if (old > 3) old = 3;
      // Objects removed by a smaller size do not come back
      for (int j = 0; j < old; j++) if (h.items[j] == null) old = j;
      if (!h.randomize()) errors++;
      check(h, old);
      if (h.q.size() >= 2) errors++;
      foreach (h.q[i]) if (h.q[i] != null && h.q[i].v != 9) errors++;
      if (h.fixed.size() != 2) errors++;   // Its size is not constrained
    end
    if (!h.randomize() with { n == 2; } || h.items.size() != 2) errors++;
    h.items.rand_mode(0);
    if (!h.randomize() with { n == 2; } || h.items.size() != 2) errors++;
    h.items.rand_mode(1);
    p.h.items = new[1];
    p.h.items[0] = new;
    if (!p.randomize() || p.h.items.size() != 4 || p.h.n != 4
        || p.h.items[0] == null || p.h.items[3] != null) errors++;
    if (errors == 0) $display("PASSED"); else $display("FAILED");
  end
endmodule
