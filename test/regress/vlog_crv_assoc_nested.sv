// IEEE 1800-2017 18.4 and 18.5.8.1: the elements of a rand associative
// array of arrays, of an array of associative arrays and the rand members
// of the elements of an associative array of structures are random, and
// constraints may select them by keys or with a foreach over every level.
module vlog_crv_assoc_nested;
  typedef enum bit [1:0] { A, B, C } e_t;
  typedef struct { rand bit [7:0] lo; rand bit [7:0] hi; bit [7:0] fixed; } p_t;
  class Cls;
    rand bit [7:0] m [int][string];
    rand int fa [2][int];
    rand int si [string][int];
    rand int u [string][2];
    rand e_t en [int][int];
    rand p_t ps [string];
    constraint c1 { foreach (m[i, j]) m[i][j] inside {[10:20]}; m[5]["x"] == 13; }
    constraint c2 { foreach (fa[i, k]) fa[i][k] == i * 100 + k; }
    constraint c3 { si["key1"][2000] == 100; si["key2"][3000] inside {200, 300}; }
    constraint c4 { u["k"][0] == 7; foreach (u["k"][i]) u["k"][i] < 10; }
    constraint c5 { foreach (en[i, j]) en[i][j] != A; }
    constraint c6 { foreach (ps[s]) ps[s].lo < ps[s].hi; ps["b"].hi == 200; }
  endclass
  initial begin
    static Cls c = new;
    static int errors = 0;
    static bit [7:0] seen [bit [7:0]];
    c.m[1]["a"] = 0; c.m[1]["b"] = 0; c.m[5]["x"] = 0;
    c.fa[0][3] = 0; c.fa[1][7] = 0; c.fa[1][-2] = 0;
    c.si = '{"key1": '{2000: 0}, "key2": '{3000: 0}};
    c.u["k"][0] = 0; c.u["k"][1] = 0;
    c.en[1][2] = A; c.en[3][4] = A;
    c.ps["a"].fixed = 1; c.ps["b"].fixed = 2;
    repeat (8) begin
      if (!c.randomize()) errors++;
      foreach (c.m[i, j]) begin
        if (!(c.m[i][j] inside {[10:20]})) errors++;
        seen[c.m[i][j]] = 1;
      end
      if (c.m[5]["x"] != 13 || c.m.size() != 2 || c.m[1].size() != 2) errors++;
      foreach (c.fa[i, k]) if (c.fa[i][k] != i * 100 + k) errors++;
      if (c.si["key1"][2000] != 100 || !(c.si["key2"][3000] inside {200, 300}))
        errors++;
      if (c.u["k"][0] != 7 || c.u["k"][1] >= 10) errors++;
      foreach (c.en[i, j]) if (c.en[i][j] == A || c.en[i][j] > C) errors++;
      foreach (c.ps[s]) if (c.ps[s].lo >= c.ps[s].hi) errors++;
      if (c.ps["b"].hi != 200 || c.ps["a"].fixed != 1 || c.ps["b"].fixed != 2)
        errors++;
    end
    if (seen.size() < 4) errors++;
    // An element which does not exist is an error of the constraint
    if (c.randomize() with { si["nokey"][1] == 3; }) errors++;
    if (errors == 0) $display("PASSED"); else $display("FAILED %0d", errors);
  end
endmodule
