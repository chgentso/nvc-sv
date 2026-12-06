// IEEE 1800-2017 18.4 & 18.5.8.1:
// - Associative array sizes are not randomized; .size()/.num() act as state values.
// - Dynamic arrays and queues of structures with array members (and of associative
//   arrays) are resized when their .size() is constrained, preserving 0..min-1,
//   default-initializing new elements, and randomizing all rand members/elements.
module vlog_rand_size_struct1;
  typedef struct {
    rand bit [7:0] arr [2];
    rand bit [7:0] x;
    int tag;
  } s_fixed_t;

  typedef struct {
    rand int dyn [];
    rand int que [$];
    rand int assoc [string];
    int tag;
  } s_dyn_t;

  // 1. Associative arrays of structs and of arrays: .size()/.num() are state
  class AssocCls;
    rand s_fixed_t ps [string];
    rand int m [int][string];
    constraint c1 {
      foreach (ps[k]) {
        ps[k].x inside {[1:50]};
        foreach (ps[k].arr[j]) ps[k].arr[j] == ps[k].x + j;
      }
      foreach (m[i, k]) m[i][k] inside {[10:20]};
    }
  endclass

  // 2. Dynamic array and queue of structs with fixed array members
  class StructFixedCls;
    rand s_fixed_t od [];
    rand s_fixed_t oq [$];
    rand bit [2:0] n;
    constraint c_od {
      foreach (od[i]) {
        od[i].x == i + 1;
        foreach (od[i].arr[j]) od[i].arr[j] == i * 10 + j;
      }
    }
    constraint c_oq {
      oq.size() == n;
      n inside {[2:4]};
      foreach (oq[i]) foreach (oq[i].arr[j]) oq[i].arr[j] == i + j + 5;
    }
  endclass

  // 3. Structs with dynamic/queue members (both fixed outer and resizable outer)
  class StructDynCls;
    rand s_dyn_t oa [2];
    rand s_dyn_t od [];
    constraint c_oa {
      foreach (oa[i]) {
        oa[i].dyn.size() == i + 2;
        foreach (oa[i].dyn[j]) oa[i].dyn[j] == i * 10 + j;
      }
    }
    constraint c_od {
      od.size() == 3;
      foreach (od[i]) {
        od[i].dyn.size() == i + 1;
        od[i].que.size() == 2;
        foreach (od[i].dyn[j]) od[i].dyn[j] == i * 100 + j;
        foreach (od[i].que[j]) od[i].que[j] == i + j + 7;
      }
    }
  endclass

  // 4. Dynamic array & queue of associative arrays, plus assoc array of dyn arrays
  class MixedAssocCls;
    rand int da [][string];
    rand int qa [$][string];
    rand int am [string][];
    constraint c_da {
      foreach (da[i, k]) da[i][k] inside {[100:110]};
    }
    constraint c_qa {
      qa.size() == 2;
      foreach (qa[i, k]) qa[i][k] == 42;
    }
    constraint c_am {
      foreach (am[k]) {
        am[k].size() == 2;
        foreach (am[k][j]) am[k][j] == j + 3;
      }
    }
  endclass

  initial begin
    static int errors = 0;

    // --- Test 1: Associative arrays ---
    begin
      static AssocCls a = new;
      a.ps["k1"].tag = 11;
      a.ps["k2"].tag = 22;
      a.m[5]["a"] = 0;
      a.m[5]["b"] = 0;
      a.m[9]["c"] = 0;

      // Matching current sizes must succeed
      if (!a.randomize() with { ps.size() == 2; ps.num() == 2; m.size() == 2; m[5].size() == 2; m[9].num() == 1; })
        errors++;
      if (a.ps.size() != 2 || a.ps["k1"].tag != 11 || a.ps["k2"].tag != 22)
        errors++;
      if (a.ps["k1"].arr[0] != a.ps["k1"].x || a.ps["k1"].arr[1] != a.ps["k1"].x + 1)
        errors++;
      if (a.m.size() != 2 || a.m[5].size() != 2 || !(a.m[5]["a"] inside {[10:20]}))
        errors++;

      // Contradicting current associative array sizes must fail (UNSAT), keys unchanged
      if (a.randomize() with { ps.size() == 3; }) errors++;
      if (a.randomize() with { ps.num() == 1; }) errors++;
      if (a.randomize() with { m.size() == 4; }) errors++;
      if (a.randomize() with { m[5].size() == 3; }) errors++;
      if (a.randomize() with { m[9].num() == 2; }) errors++;
      if (a.ps.size() != 2 || a.m.size() != 2 || a.m[5].size() != 2) errors++;
    end

    // --- Test 2: Dynamic array & queue of structs with fixed array members ---
    begin
      static StructFixedCls s = new;

      // Grow od from 0 to 3, and randomize oq.size() == n in [2:4]
      if (!s.randomize() with { od.size() == 3; }) errors++;
      if (s.od.size() != 3) errors++;
      foreach (s.od[i]) begin
        if (s.od[i].x != i + 1) errors++;
        foreach (s.od[i].arr[j])
          if (s.od[i].arr[j] != i * 10 + j) errors++;
        s.od[i].tag = 100 + i;
      end
      if (s.oq.size() != s.n || !(s.n inside {[2:4]})) errors++;
      foreach (s.oq[i]) foreach (s.oq[i].arr[j])
        if (s.oq[i].arr[j] != i + j + 5) errors++;

      // Grow od from 3 to 5: preserve tags 0..2, default-init 3..4
      if (!s.randomize() with { od.size() == 5; }) errors++;
      if (s.od.size() != 5) errors++;
      for (int i = 0; i < 3; i++)
        if (s.od[i].tag != 100 + i) errors++;
      for (int i = 3; i < 5; i++)
        if (s.od[i].tag != 0) errors++;
      foreach (s.od[i]) foreach (s.od[i].arr[j])
        if (s.od[i].arr[j] != i * 10 + j) errors++;

      // Shrink od from 5 to 2: preserve tags 0..1
      if (!s.randomize() with { od.size() == 2; }) errors++;
      if (s.od.size() != 2 || s.od[0].tag != 100 || s.od[1].tag != 101) errors++;
      foreach (s.od[i]) foreach (s.od[i].arr[j])
        if (s.od[i].arr[j] != i * 10 + j) errors++;

      // rand_mode(0) keeps size fixed
      s.od.rand_mode(0);
      if (s.randomize() with { od.size() == 4; }) errors++;
      if (!s.randomize() with { od.size() == 2; }) errors++;
      if (s.od.size() != 2) errors++;
      s.od.rand_mode(1);
    end

    // --- Test 3: Structs with dynamic/queue members (outer + inner resize) ---
    begin
      static StructDynCls d = new;
      if (!d.randomize()) errors++;
      foreach (d.oa[i]) begin
        if (d.oa[i].dyn.size() != i + 2) errors++;
        foreach (d.oa[i].dyn[j])
          if (d.oa[i].dyn[j] != i * 10 + j) errors++;
      end
      if (d.od.size() != 3) errors++;
      foreach (d.od[i]) begin
        if (d.od[i].dyn.size() != i + 1 || d.od[i].que.size() != 2) errors++;
        foreach (d.od[i].dyn[j])
          if (d.od[i].dyn[j] != i * 100 + j) errors++;
        foreach (d.od[i].que[j])
          if (d.od[i].que[j] != i + j + 7) errors++;
      end
    end

    // --- Test 4: Dynamic array / queue of assoc arrays & assoc of dyn arrays ---
    begin
      static MixedAssocCls mx = new;
      mx.da = new[1];
      mx.da[0]["x"] = 0;
      mx.da[0]["y"] = 0;
      mx.am["p"] = new[0];
      mx.am["q"] = new[4];

      if (!mx.randomize() with { da.size() == 3; da[0].size() == 2; }) errors++;
      if (mx.da.size() != 3 || mx.da[0].size() != 2 || mx.da[1].size() != 0 || mx.da[2].size() != 0)
        errors++;
      if (!(mx.da[0]["x"] inside {[100:110]}) || !(mx.da[0]["y"] inside {[100:110]}))
        errors++;
      if (mx.qa.size() != 2 || mx.qa[0].size() != 0) errors++;
      if (mx.am.size() != 2 || mx.am["p"].size() != 2 || mx.am["q"].size() != 2)
        errors++;
      foreach (mx.am[k, j])
        if (mx.am[k][j] != j + 3) errors++;

      // Inner assoc array size mismatch must fail
      if (mx.randomize() with { da.size() == 3; da[0].size() == 5; }) errors++;
    end

    if (errors == 0) $display("PASSED");
    else $display("FAILED %0d", errors);
  end
endmodule
