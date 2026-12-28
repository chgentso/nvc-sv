// always_comb sensitivity includes the receiver of a method call, skips
// static class receivers and this, excludes mutated queues, and skips
// hierarchical interface task callees.
interface compat0321_sens_if;
  logic flag;
  task set_flag();
    flag = 1'b1;
  endtask
endinterface

module compat0321_sens1;

  class helper_c;
    int base = 10;
    static function int add_one(int v);
      return v + 1;
    endfunction
    function int get_base();
      return this.base;
    endfunction
  endclass

  int q[$];
  int mq[$];
  int a = 0;
  int y, ys, yt, ym;
  helper_c h = new;
  compat0321_sens_if sif ();
  logic sel = 0;

  always_comb y = q.size();

  always_comb ys = helper_c::add_one(a);

  always_comb yt = (h != null) ? h.get_base() : 0;

  always_comb begin
    sif.flag = 1'b0;
    if (sel)
      sif.set_flag();
  end

  always_comb begin
    mq.delete();
    mq.push_back(a);
    ym = mq.size();
  end

  initial begin
    #1;
    if (y !== 0) $fatal(1, "y0=%0d", y);
    if (ys !== 1) $fatal(1, "ys0=%0d", ys);
    if (yt !== 10) $fatal(1, "yt0=%0d", yt);
    if (ym !== 1 || mq.size() != 1 || mq[0] != 0)
      $fatal(1, "ym0=%0d sz=%0d", ym, mq.size());
    q.push_back(1);
    a = 5;
    #1;
    if (y !== 1) $fatal(1, "y1=%0d", y);
    if (ys !== 6) $fatal(1, "ys1=%0d", ys);
    if (ym !== 1 || mq.size() != 1 || mq[0] != 5)
      $fatal(1, "ym1=%0d v=%0d", ym, mq[0]);
    q.push_back(2);
    sel = 1'b1;
    #1;
    if (y !== 2) $fatal(1, "y2=%0d", y);
    if (sif.flag !== 1'b1) $fatal(1, "sif.flag=%b", sif.flag);
    $display("PASSED");
    $finish;
  end

endmodule
