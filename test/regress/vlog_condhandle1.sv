// A conditional expression of class handles compared with a handle is a
// comparison of handles, not of vectors (IEEE 1800-2017 11.4.11)
module vlog_condhandle1;
  class base_t; endclass
  class derived_t extends base_t; endclass

  base_t h1, h2;
  derived_t d;
  logic c1, c0;

  initial begin
    h1 = new; h2 = new; d = new;
    c1 = 1; c0 = 0;
    if ((c1 ? h1 : h2) != h1) $display("FAILED 1");
    if ((c0 ? h1 : h2) == h1) $display("FAILED 2");
    if (!((c0 ? h1 : h2) == h2)) $display("FAILED 3");
    if ((c1 ? h1 : null) == null) $display("FAILED 4");
    if ((c0 ? h1 : null) != null) $display("FAILED 5");
    if ((c1 ? d : h1) != d) $display("FAILED 6");
    if (h1 == (c0 ? h2 : h1)) $display("PASSED");
  end
endmodule
