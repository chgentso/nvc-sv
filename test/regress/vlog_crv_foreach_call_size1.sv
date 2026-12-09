// A foreach over a queue or dynamic array that the solver sizes, with a
// function call in the body, must be unrolled over the solved size
module vlog_crv_foreach_call_size1;

  class C;
    rand bit [7:0] q[$];
    rand bit [7:0] da[];
    rand int unsigned n;

    function int lim(int i);
      return i + 10;
    endfunction

    constraint c_sz {
      q.size() == 5;
      n inside {[1:6]};
      da.size() == n;
    }

    constraint c_el {
      foreach (q[i]) q[i] < lim(i);
      foreach (da[i]) da[i] == lim(i);
    }
  endclass

  class D;
    rand bit [7:0] q[$];

    function int dbl(int i);
      return 2 * i;
    endfunction
  endclass

  initial begin
    static C o = new;
    static D d = new;
    static int bad = 0;
    repeat (20) begin
      if (!o.randomize()) bad++;
      if (o.q.size() != 5) bad++;
      if (o.da.size() != o.n) bad++;
      foreach (o.q[i]) if (o.q[i] >= i + 10) bad++;
      foreach (o.da[i]) if (o.da[i] != i + 10) bad++;
      if (!d.randomize() with {
            q.size() inside {[1:7]};
            foreach (q[i]) q[i] == dbl(i);
          }) bad++;
      if (d.q.size() < 1 || d.q.size() > 7) bad++;
      foreach (d.q[i]) if (d.q[i] != 2 * i) bad++;
    end
    if (bad == 0)
      $display("PASSED");
    else
      $display("FAILED %0d", bad);
  end

endmodule
