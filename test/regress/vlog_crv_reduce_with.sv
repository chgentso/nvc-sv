// IEEE 1800-2017 18.5.8.2 and 7.12.3: array reduction methods with a with
// clause in constraints, over arrays of structures (the with variable
// stands for an element), dynamic arrays, queues and associative arrays
// (whose index is the key).
module vlog_crv_reduce_with;
  typedef enum { RD, WR, NOP } k_e;
  typedef struct { rand bit [3:0] x; rand k_e k; } s_t;
  class C;
    rand s_t fa [6];
    rand s_t da [];
    rand bit [3:0] q [$];
    rand bit [7:0] aa [int];
    rand k_e ka [8];
    constraint c0 { ka.sum() with (item == WR ? 1 : 0) == 3; }
    constraint c1 { fa.sum() with (int'(item.x)) == 30; fa.sum() with (int'(item.k == WR)) == 2; }
    constraint c2 { da.size() == 4; da.sum() with (int'(item.x)) == 20; da.and() with (item.k != NOP) == 1; }
    constraint c3 { q.size() == 5; q.sum() with (int'(item > 7)) == 2; q.or() with (item[0]) == 0; }
    constraint c4 { aa.sum() with (int'(item)) == 50; aa.xor() with (item[1]) == 1; }
  endclass
  initial begin
    static C c = new;
    static int errors = 0;
    int n;
    c.aa[3] = 0; c.aa[9] = 0; c.aa[-1] = 0;
    repeat (5) begin
      if (!c.randomize()) errors++;
      n = 0; foreach (c.ka[i]) n += c.ka[i] == WR; if (n != 3) errors++;
      n = 0; foreach (c.fa[i]) n += c.fa[i].x; if (n != 30) errors++;
      n = 0; foreach (c.fa[i]) n += c.fa[i].k == WR; if (n != 2) errors++;
      n = 0; foreach (c.da[i]) begin n += c.da[i].x; if (c.da[i].k == NOP) errors++; end
      if (n != 20 || c.da.size() != 4) errors++;
      n = 0; foreach (c.q[i]) begin n += c.q[i] > 7; if (c.q[i][0]) errors++; end
      if (n != 2 || c.q.size() != 5) errors++;
      n = 0; foreach (c.aa[i]) n += c.aa[i]; if (n != 50) errors++;
    end
    if (errors == 0) $display("PASSED"); else $display("FAILED %0d", errors);
  end
endmodule
