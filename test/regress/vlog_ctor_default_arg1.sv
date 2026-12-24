// Verify IEEE 1800-2023 8.17 'default' constructor argument forwarding in
// function new(..., default, ...), super.new(default), and extends Base(default).

module vlog_ctor_default_arg1;
  class Base;
    string label;
    int    tag;
    function new(string label, output int out_tag);
      this.label = label;
      this.tag = 42;
      out_tag = this.tag;
    endfunction
  endclass

  class SubImplicit extends Base(default);
  endclass

  class SubExplicit extends Base;
    function new(default);
    endfunction
  endclass

  class SubBefore extends Base;
    int sz;
    function new(int sz, default);
      super.new(default);
      this.sz = sz;
    endfunction
  endclass

  class SubAfter extends SubBefore;
    bit en;
    function new(default, bit en);
      super.new(default);
      this.en = en;
    endfunction
  endclass

  initial begin
    int t1 = 0, t2 = 0, t3 = 0, t4 = 0;
    SubImplicit s1 = new("imp", t1);
    SubExplicit s2 = new("exp", t2);
    SubBefore   s3 = new(7, "bef", t3);
    SubAfter    s4 = new(9, "aft", t4, 1'b1);

    if (s1.label != "imp" || t1 !== 42)
      $fatal(1, "SubImplicit mismatch: %s %0d", s1.label, t1);
    if (s2.label != "exp" || t2 !== 42)
      $fatal(1, "SubExplicit mismatch: %s %0d", s2.label, t2);
    if (s3.sz !== 7 || s3.label != "bef" || t3 !== 42)
      $fatal(1, "SubBefore mismatch: %0d %s %0d", s3.sz, s3.label, t3);
    if (s4.sz !== 9 || s4.label != "aft" || t4 !== 42 || s4.en !== 1'b1)
      $fatal(1, "SubAfter mismatch: %0d %s %0d %b", s4.sz, s4.label, t4, s4.en);

    $display("PASSED");
  end
endmodule
