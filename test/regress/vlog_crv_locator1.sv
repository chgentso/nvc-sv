// IEEE 1800-2017 7.12.1 and 18.5.8.2: the size of the queue a locator
// method with a with clause returns is the number of elements it finds
// (at most one for find_first and find_last), and that of min() and max()
// is one unless the array is empty, so it can be used in a constraint.
module vlog_crv_locator1;
  typedef enum { RD, WR, NOP } k_e;
  typedef struct { rand bit [3:0] x; rand k_e k; } s_t;
  class C;
    rand bit [7:0] a [6];
    rand bit [3:0] d [];
    rand s_t items [8];
    rand bit [3:0] q [$];
    constraint c1 { a.find(x) with (x > 200).size() == 2; a.find_index with (item < 10).size() == 1; }
    constraint c2 { a.find_first(x) with (x == 50).size() == 0; }
    constraint c3 { d.size() == 5; d.find_last_index with (item == 3).size() == 1; d.find with (item == 3).size() == 2; }
    constraint c4 { items.find(it) with (it.k == WR).size() == 3; items.find_first_index(it) with (it.x == 15 && it.k == RD).size() == 1; }
    constraint c5 { q.size() inside {[1:4]}; q.max().size() == 1; q.find with (item.index > 1).size() == q.size() - 2 || q.size() < 2; }
  endclass
  initial begin
    static C c = new;
    static int errors = 0;
    int n, m;
    repeat (5) begin
      if (!c.randomize()) errors++;
      n = 0; m = 0; foreach (c.a[i]) begin n += c.a[i] > 200; m += c.a[i] < 10; if (c.a[i] == 50) errors++; end
      if (n != 2 || m != 1) errors++;
      n = 0; foreach (c.d[i]) n += c.d[i] == 3; if (n != 2 || c.d.size() != 5) errors++;
      n = 0; m = 0; foreach (c.items[i]) begin n += c.items[i].k == WR; m += c.items[i].x == 15 && c.items[i].k == RD; end
      if (n != 3 || m < 1) errors++;
      if (c.q.size() < 1 || c.q.size() > 4) errors++;
    end
    if (errors == 0) $display("PASSED"); else $display("FAILED %0d", errors);
  end
endmodule
