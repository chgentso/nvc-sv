// An unpacked array of unpacked structures is held as a dynamic array of fixed
// size, but its index counts from the bounds it was declared with (IEEE
// 1800-2017 7.4): in a constraint, an element selected by a random or known
// index, the index of a foreach and the check that an element exists use them.
typedef struct { rand int a; int b; } e_t;
typedef struct { int lo; int hi; } r_t;
localparam r_t TBR[1:4] = '{'{100, 101}, '{200, 201}, '{300, 301}, '{400, 401}};
localparam r_t TBD[3:0] = '{'{-4, -3}, '{-2, -1}, '{5, 6}, '{7, 8}};

function automatic int twice(int x);
  return 2 * x;
endfunction

class svcrvstructbounds1_c;
  rand e_t up[1:4];          // Unrolled foreach: a function call
  rand e_t dn[3:0];          // Unrolled foreach: dist
  rand e_t fl[2:5];          // Foreach the solver iterates
  e_t tab[3:1];              // State
  rand int k, x, m, y, n, z, ridx, rval, didx, dval, sel, pick;
  function new;
    foreach (tab[i]) tab[i].b = i * 10;
  endfunction
  constraint c1 { k inside {[1:4]}; foreach (up[i]) up[i].a == twice(i); x == up[k].a; }
  constraint c2 { foreach (dn[i]) dn[i].a dist {i := 1}; }
  constraint c3 { foreach (fl[i]) fl[i].a == 3 * i; n inside {[2:5]}; z == fl[n].a; }
  constraint c4 { m inside {[1:3]}; y == tab[m].b; }
  constraint c5 { ridx inside {[1:4]}; rval inside {[TBR[ridx].lo:TBR[ridx].hi]}; }
  constraint c6 { didx inside {[0:3]}; dval == TBD[didx].hi; }
  constraint c7 { sel inside {[1:4]}; foreach (TBR[i]) (sel == i) -> pick == TBR[i].hi; }
endclass

module svcrvstructbounds1;
  initial begin
    automatic svcrvstructbounds1_c o = new;
    automatic int errs = 0;
    repeat (20) begin
      if (!o.randomize()) begin errs++; $error("randomize failed"); end
      else begin
        foreach (o.up[i]) if (o.up[i].a != 2 * i) begin errs++; $error("up[%0d]=%0d", i, o.up[i].a); end
        if (o.x != 2 * o.k) begin errs++; $error("k=%0d x=%0d", o.k, o.x); end
        foreach (o.dn[i]) if (o.dn[i].a != i) begin errs++; $error("dn[%0d]=%0d", i, o.dn[i].a); end
        foreach (o.fl[i]) if (o.fl[i].a != 3 * i) begin errs++; $error("fl[%0d]=%0d", i, o.fl[i].a); end
        if (o.z != 3 * o.n) begin errs++; $error("n=%0d z=%0d", o.n, o.z); end
        if (o.y != 10 * o.m) begin errs++; $error("m=%0d y=%0d", o.m, o.y); end
        if (o.rval < TBR[o.ridx].lo || o.rval > TBR[o.ridx].hi)
          begin errs++; $error("ridx=%0d rval=%0d", o.ridx, o.rval); end
        if (o.dval != TBD[o.didx].hi) begin errs++; $error("didx=%0d dval=%0d", o.didx, o.dval); end
        if (o.pick != TBR[o.sel].hi) begin errs++; $error("sel=%0d pick=%0d", o.sel, o.pick); end
      end
    end
    if (errs == 0) $display("PASSED");
  end
endmodule
