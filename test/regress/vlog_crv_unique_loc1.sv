// IEEE 1800-2017 7.12.1 and 18.5.8.2: unique() and unique_index() locator
// methods (with or without a with clause) counted via .size() in constraints.
module vlog_crv_unique_loc1;
  typedef struct { rand bit [3:0] x; rand bit [1:0] k; } s_t;

  class FixedC;
    rand bit [3:0] a [5];
    rand bit [3:0] b [4];
    rand bit [3:0] c [4];
    rand bit [3:0] u [4];
    rand bit [3:0] w1 [5];
    rand bit [3:0] w2 [4];
    rand s_t items [5];

    constraint c_a  { a.unique().size() == 3; }
    constraint c_b  { b.unique().size() == 1; }
    constraint c_c  { c.unique().size() == 4; }
    constraint c_u  { u.unique_index().size() == 2; }
    constraint c_w1 { w1.unique() with (item % 4).size() == 2; }
    constraint c_w2 { w2.unique_index() with (item + 1).size() == 3; }
    constraint c_it { items.unique(it) with (it.k).size() == 2; }
  endclass

  class DynQueueC;
    rand bit [3:0] d_fix [];
    rand bit [3:0] d_dyn [];
    rand bit [3:0] q_zero [$];
    rand bit [3:0] q_one [$];
    rand bit [3:0] q_with [$];

    constraint c_dfix  { d_fix.size() == 5; d_fix.unique().size() == 3; }
    constraint c_ddyn  { d_dyn.size() inside {[0:5]}; d_dyn.unique().size() == 3; }
    constraint c_qzero { q_zero.size() inside {[0:3]}; q_zero.unique().size() == 0; }
    constraint c_qone  { q_one.size() == 1; q_one.unique().size() == 1; }
    constraint c_qwith { q_with.size() inside {[2:5]}; q_with.unique() with (item % 3).size() == 2; }
  endclass

  class AssocC;
    rand bit [3:0] aa [int];
    rand bit [3:0] aa2 [int];

    constraint c_aa  { aa.unique().size() == 2; }
    constraint c_aa2 { aa2.unique() with (item % 4).size() == 3; }
  endclass

  class StateC;
    int s_fix [4];
    int s_dyn [];
    int s_aa [int];
    rand int x1;
    rand int x2;
    rand int x3;
    rand int x4;

    constraint c_s1 { x1 == s_fix.unique().size(); }
    constraint c_s2 { x2 == s_dyn.unique().size(); }
    constraint c_s3 { x3 inside {[1:4]}; s_fix.unique() with (item % x3).size() == 2; }
    constraint c_s4 { x4 == s_aa.unique().size(); }
  endclass

  class UnsatC;
    rand bit [3:0] a [4];
    constraint c_unsat { a.unique().size() == 5; }
  endclass

  initial begin
    static FixedC fc = new;
    static DynQueueC dc = new;
    static AssocC ac = new;
    static StateC sc = new;
    static UnsatC uc = new;
    static int errors = 0;

    repeat (5) begin
      if (!fc.randomize()) errors++;
      if (fc.a.unique().size() != 3) errors++;
      if (fc.b.unique().size() != 1) errors++;
      if (fc.c.unique().size() != 4) errors++;
      if (fc.u.unique_index().size() != 2) errors++;
      if (fc.w1.unique() with (item % 4).size() != 2) errors++;
      if (fc.w2.unique_index() with (item + 1).size() != 3) errors++;
      if (fc.items.unique(it) with (it.k).size() != 2) errors++;
    end

    repeat (5) begin
      if (!dc.randomize()) errors++;
      if (dc.d_fix.size() != 5 || dc.d_fix.unique().size() != 3) errors++;
      if (dc.d_dyn.size() < 3 || dc.d_dyn.size() > 5 || dc.d_dyn.unique().size() != 3) errors++;
      if (dc.q_zero.size() != 0 || dc.q_zero.unique().size() != 0) errors++;
      if (dc.q_one.size() != 1 || dc.q_one.unique().size() != 1) errors++;
      if (dc.q_with.size() < 2 || dc.q_with.size() > 5) errors++;
      if (dc.q_with.unique() with (item % 3).size() != 2) errors++;
    end

    ac.aa[10] = 0; ac.aa[20] = 0; ac.aa[30] = 0; ac.aa[40] = 0;
    ac.aa2[1] = 0; ac.aa2[2] = 0; ac.aa2[3] = 0; ac.aa2[4] = 0;
    repeat (5) begin
      if (!ac.randomize()) errors++;
      if (ac.aa.unique().size() != 2) errors++;
      if (ac.aa2.unique() with (item % 4).size() != 3) errors++;
    end

    sc.s_fix = '{10, 20, 10, 30};
    sc.s_dyn = new[4];
    sc.s_dyn = '{5, 5, 5, 5};
    sc.s_aa[1] = 7; sc.s_aa[2] = 8; sc.s_aa[3] = 7;
    repeat (3) begin
      if (!sc.randomize()) errors++;
      if (sc.x1 != 3) errors++;
      if (sc.x2 != 1) errors++;
      if (sc.s_fix.unique() with (item % sc.x3).size() != 2) errors++;
      if (sc.x4 != 2) errors++;
    end

    if (uc.randomize() != 0) errors++;

    if (errors == 0)
      $display("PASSED");
    else
      $display("FAILED %0d", errors);
  end
endmodule
