// IEEE 1800-2017 18.4: the rand members of the elements of a rand array of
// unpacked structures are random whatever their type, including arrays
// and structures, and 18.5.8.1 allows a foreach over an array member of
// an element.  The sizes of the arrays do not change.
module vlog_crv_struct_arrmem;
  typedef struct { rand bit [3:0] a; rand bit [3:0] b; } sub_t;
  typedef struct {
    rand sub_t subs [2];
    rand bit [3:0] v [3];
    rand int dyn [];
    rand int que [$];
    rand int assoc [string];
    rand bit [3:0] m [2][2];
    rand sub_t one;
    rand bit [3:0] z;
    bit [3:0] fixed;
  } outer_t;
  class C;
    rand outer_t oa [2];
    rand outer_t od [];
    constraint c1 {
      foreach (oa[i]) {
        oa[i].z == i;
        foreach (oa[i].v[j]) oa[i].v[j] == i + j;
        foreach (oa[i].subs[j]) oa[i].subs[j].b == 2 * i + j;
        foreach (oa[i].dyn[j]) oa[i].dyn[j] inside {[10:19]};
        foreach (oa[i].que[j]) oa[i].que[j] inside {[20:29]};
        oa[i].assoc["x"] inside {[30:39]};
        foreach (oa[i].m[j, k]) oa[i].m[j][k] == j * 2 + k;
        oa[i].one.a == 9;
      }
    }
    constraint c2 { foreach (od[i]) foreach (od[i].v[j]) od[i].v[j] < 3; od[0].subs[1].a == 7; }
  endclass
  initial begin
    static C c = new;
    static int errors = 0;
    static bit [3:0] seen [bit [3:0]];
    foreach (c.oa[i]) begin
      c.oa[i].dyn = new[2];
      c.oa[i].que = '{0, 0, 0};
      c.oa[i].assoc = '{"x": 0, "y": 0};
      c.oa[i].fixed = 4'h5;
    end
    c.od = new[2];
    repeat (4) begin
      if (!c.randomize()) errors++;
      foreach (c.oa[i]) begin
        if (c.oa[i].z != i || c.oa[i].fixed != 4'h5 || c.oa[i].one.a != 9)
          errors++;
        foreach (c.oa[i].v[j]) if (c.oa[i].v[j] != i + j) errors++;
        foreach (c.oa[i].subs[j]) begin
          if (c.oa[i].subs[j].b != 2 * i + j) errors++;
          seen[c.oa[i].subs[j].a] = 1;
        end
        if (c.oa[i].dyn.size() != 2 || c.oa[i].que.size() != 3) errors++;
        foreach (c.oa[i].dyn[j]) if (!(c.oa[i].dyn[j] inside {[10:19]})) errors++;
        foreach (c.oa[i].que[j]) if (!(c.oa[i].que[j] inside {[20:29]})) errors++;
        if (!(c.oa[i].assoc["x"] inside {[30:39]})) errors++;
        foreach (c.oa[i].m[j, k]) if (c.oa[i].m[j][k] != j * 2 + k) errors++;
      end
      if (c.od.size() != 2 || c.od[0].subs[1].a != 7) errors++;
      foreach (c.od[i]) foreach (c.od[i].v[j]) if (c.od[i].v[j] >= 3) errors++;
    end
    if (seen.size() < 4) errors++;
    if (errors == 0) $display("PASSED"); else $display("FAILED %0d", errors);
  end
endmodule
