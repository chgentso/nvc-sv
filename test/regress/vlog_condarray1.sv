// The conditional operator with unpacked array operands (IEEE 1800-2017
// 11.4.11): a known condition chooses one array; with an x or z condition
// the arrays are combined element by element, equal elements are kept and
// differing ones are the default of the element type (Table 7-1).
module vlog_condarray1;
  class cls_t;
  endclass

  typedef int iarr_t [2];
  typedef logic [3:0] l4_t [2];
  typedef struct packed { logic [3:0] x; bit [3:0] y; } st_t;

  iarr_t ia, ib, ir;
  l4_t la, lb, lr;
  logic [3:0] ma [2][2], mb [2][2], mr [2][2];
  st_t sa [2], sb [2], sr [2];
  real ra [2], rb [2], rr [2];
  string s1 [2], s2 [2], sres [2];
  int da [], db [], dr [];
  int qa [$], qb [$], qr [$];
  real xa, xb, xr;
  string ta, tb, tr;
  cls_t h1, h2, hr;
  logic c, c1, c0;
  bit b1;

  initial begin
    ia = '{3, 7}; ib = '{2, 7};
    la = '{4'b1010, 4'b1100}; lb = '{4'b1010, 4'b0110};
    ma = '{'{1, 2}, '{3, 4}}; mb = '{'{1, 2}, '{3, 5}};
    sa = '{'{4'h1, 4'h2}, '{4'h3, 4'h4}}; sb = '{'{4'h1, 4'h2}, '{4'h3, 4'h5}};
    ra = '{1.5, 2.5}; rb = '{1.5, 3.5};
    s1 = '{"a", "b"}; s2 = '{"a", "c"};
    da = '{1, 2, 3}; db = '{1, 5, 3};
    qa = '{4, 5}; qb = '{4, 6, 7};
    xa = 1.5; xb = 2.5; ta = "foo"; tb = "bar";
    h1 = new; h2 = new;
    c = 1'bx; c1 = 1; c0 = 0;

    // Known condition
    ir = c1 ? ia : ib; $display("int 1: %p", ir);
    ir = c0 ? ia : ib; $display("int 0: %p", ir);
    $display("eq: %b %b %b %b", (c1 ? la : lb) == la, (c0 ? la : lb) == la,
             (c1 ? la : lb) === la, (c0 ? la : la) != la);
    rr = c1 ? ra : rb; $display("real 1: %p", rr);
    rr = c0 ? ra : rb; $display("real 0: %p", rr);
    b1 = 1; rr = b1 ? ra : rb; $display("real bit 1: %p", rr);
    sres = c1 ? s1 : s2; $display("string 1: %p", sres);
    $display("string eq: %b %b", (c1 ? s1 : s2) == s1, (c0 ? s1 : s2) == s1);
    $display("real eq: %b %b", (c1 ? ra : rb) == ra, (c0 ? ra : rb) == ra);
    dr = c0 ? da : db; $display("dyn 0: %p", dr);
    $display("dyn eq: %b %b", (c1 ? da : db) == da, (c0 ? da : db) == da);

    // Unknown condition
    ir = c ? ia : ib; $display("int x: %p", ir);
    lr = c ? la : lb; $display("l4 x: %b %b", lr[0], lr[1]);
    mr = c ? ma : mb; $display("2d x: %p", mr);
    sr = c ? sa : sb; $display("struct x: %b %b", sr[0], sr[1]);
    rr = c ? ra : rb; $display("real x: %p", rr);
    sres = c ? s1 : s2; $display("string x: %p", sres);
    dr = c ? da : db; $display("dyn x: %p", dr);
    qr = c ? qa : qb; $display("queue x: %p (%0d)", qr, qr.size());
    $display("x eq: %b %b %b %b", (c ? la : la) == la, (c ? la : lb) === lb,
             (c ? ra : ra) == ra, (c ? s1 : s1) == s1);
    xr = c ? xa : xb; $display("real scalar x: %f %f", xr, c ? xa : xa);
    tr = c ? ta : tb; $display("string scalar x: '%s' '%s'", tr, c ? ta : ta);
    hr = c ? h1 : h2; $display("handle x: %b", hr == null);
    hr = c ? h1 : h1; $display("handle x same: %b", hr == h1);
  end
endmodule
