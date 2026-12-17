// Interfaces whose packed structure parameter is wider than 64 bits and
// differs only in some bits are not the same specialisation
package vlog_ifkey1_pkg;
  typedef struct packed {
    int a;
    int b;
    int c;
  } cfg_t;
endpackage

interface vlog_ifkey1_if #(parameter vlog_ifkey1_pkg::cfg_t cfg = '0) ();
  typedef logic [cfg.a-1:0] t_t;
endinterface

module vlog_ifkey1_leaf (vlog_ifkey1_if io, output int w);
  typedef io.t_t t_t;
  assign w = $bits(t_t);
endmodule

module vlog_ifkey1_wrap #(parameter vlog_ifkey1_pkg::cfg_t cfg = '0)
  (output int w);
  localparam vlog_ifkey1_pkg::cfg_t lcfg = '{
    a: cfg.a, b: cfg.b, c: $clog2(cfg.c)
  };
  vlog_ifkey1_if #(lcfg) i ();
  vlog_ifkey1_leaf l (.io(i), .w(w));
endmodule

module vlog_ifkey1;
  localparam vlog_ifkey1_pkg::cfg_t c0 = '{a: 4, b: 1, c: 8};
  localparam vlog_ifkey1_pkg::cfg_t c1 = '{a: 9, b: 1, c: 8};
  localparam vlog_ifkey1_pkg::cfg_t c2 = '{a: 6, b: 2, c: 16};

  int w0, w1, w2;

  vlog_ifkey1_wrap #(c0) u0 (w0);
  vlog_ifkey1_wrap #(c1) u1 (w1);   // Differs only in the top bits
  vlog_ifkey1_wrap #(c2) u2 (w2);

  initial begin
    #1;
    if (w0 !== 4) $display("FAILED: w0=%0d", w0);
    if (w1 !== 9) $display("FAILED: w1=%0d", w1);
    if (w2 !== 6) $display("FAILED: w2=%0d", w2);
    $display("PASSED");
  end
endmodule
