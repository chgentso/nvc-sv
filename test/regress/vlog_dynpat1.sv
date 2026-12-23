// Keyed/default assignment patterns on dynamic arrays and queues,
// dynamic array new[n]('{...}), bounded queue patterns, and cross-type splicing.
module vlog_dynpat1;
  typedef enum { E0 = 0, E1 = 1, E2 = 2 } idx_e;
  typedef struct { int a; byte b; } pair_t;
  typedef int qi_t[$];
  typedef int di_t[];
  typedef byte qb_t[$];
  typedef int bounded_q_t[$:1];

  int init_dyn[] = new[3] ('{1: 11, default: 7});
  int enum_dyn[] = '{E2: 30, E0: 10, E1: 20};
  int gap_q[$] = '{3: 42, default: 5};
  pair_t struct_dyn[] = '{E1: '{2, 8'h22}, E0: '{1, 8'h11}};

  function automatic int sum_q(qi_t q);
    int s = 0;
    foreach (q[i]) s += q[i];
    return s;
  endfunction

  initial begin
    automatic int n = 4;
    automatic int zero = 0;
    int d[];
    int ua[][2];
    pair_t ps[];
    logic [6:0] l4[];
    qi_t q;
    di_t qd[$];

    if (init_dyn.size() != 3 || init_dyn[0] != 7 || init_dyn[1] != 11 || init_dyn[2] != 7)
      $fatal(1, "FAIL init_dyn");
    if (enum_dyn.size() != 3 || enum_dyn[0] != 10 || enum_dyn[1] != 20 || enum_dyn[2] != 30)
      $fatal(1, "FAIL enum_dyn");
    if (gap_q.size() != 4 || gap_q[0] != 5 || gap_q[2] != 5 || gap_q[3] != 42)
      $fatal(1, "FAIL gap_q");
    if (struct_dyn.size() != 2 || struct_dyn[0].a != 1 || struct_dyn[1].b != 8'h22)
      $fatal(1, "FAIL struct_dyn");

    // Runtime-sized new[] with out-of-range keys ignored and zero size
    d = new[n] ('{10: 99, 2: n * 3, default: n + 1});
    if (d.size() != 4 || d[0] != 5 || d[1] != 5 || d[2] != 12 || d[3] != 5)
      $fatal(1, "FAIL runtime new with default");

    d = new[n] ('{1: 8, 4: 9});
    if (d.size() != 4 || d[0] != 0 || d[1] != 8 || d[2] != 0 || d[3] != 0)
      $fatal(1, "FAIL runtime new without default");

    d = new[zero] ('{0: 1, default: 2});
    if (d.size() != 0)
      $fatal(1, "FAIL zero-size new");

    // 4-state default value for unspecified elements
    l4 = new[3] ('{0: 7'h12, 2: 7'h34});
    if (l4[0] !== 7'h12 || l4[1] !== 7'bx || l4[2] !== 7'h34)
      $fatal(1, "FAIL 4-state default");

    // Aggregate element defaults
    ua = new[2] ('{1: '{15, 16}, default: 17});
    if (ua.size() != 2 || ua[0][0] != 17 || ua[0][1] != 17 || ua[1][0] != 15 || ua[1][1] != 16)
      $fatal(1, "FAIL nested fixed array default");

    ps = new[2] ('{0: '{a: 3, b: 4}, default: 9});
    if (ps.size() != 2 || ps[0].a != 3 || ps[0].b != 4 || ps[1].a != 9 || ps[1].b != 9)
      $fatal(1, "FAIL struct default");

    // Typed queue pattern inside new[] (sized then padded)
    d = new[4] (qi_t'{0: 33});
    if (d.size() != 4 || d[0] != 33 || d[1] != 0 || d[3] != 0)
      $fatal(1, "FAIL queue pattern in new");

    // Bounded queue typed pattern clamped to bound + 1
    q = {bounded_q_t'{1, 2, 3}, 9};
    if (q.size() != 3 || q[0] != 1 || q[1] != 2 || q[2] != 9)
      $fatal(1, "FAIL bounded queue pattern");

    // Keyed pattern as subroutine arg and nested dynamic array in queue
    if (sum_q('{2: 3, default: 1}) != 5)
      $fatal(1, "FAIL sum_q");

    qd = '{1: '{0: 7}, 0: '{8, 9}};
    if (qd.size() != 2 || qd[0].size() != 2 || qd[0][0] != 8 || qd[1].size() != 1 || qd[1][0] != 7)
      $fatal(1, "FAIL nested qd");

    // Cross-type splicing (signed byte queue into int queue/dynarray)
    q = {qb_t'{-8'sd1, 8'sd2}, 3};
    if (q.size() != 3 || q[0] !== 32'hffff_ffff || q[1] !== 32'd2 || q[2] !== 32'd3)
      $fatal(1, "FAIL cross-type splice");

    $display("PASSED");
  end
endmodule
