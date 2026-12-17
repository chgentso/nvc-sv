// The conditional operator with an x or z condition on unpacked
// structures, arrays of them and arrays of arrays (IEEE 1800-2017
// 11.4.11): equal values are kept, a structure that differs is the
// default value of its type, and arrays are combined element by element
module vlog_condstruct2;
  typedef struct { logic [3:0] first; logic [3:0] second; } st_t;
  typedef st_t st_arr_t[2];
  typedef struct { bit [3:0] a; string s; real r; } mix_t;
  typedef struct { logic [3:0] a; mix_t in; } nest_t;

  localparam st_arr_t SA = 1'bx ? '{'{4'h1, 4'h2}, '{4'h3, 4'h4}}
                                 : '{'{4'h1, 4'h2}, '{4'h3, 4'h5}};

  logic cx = 'x, c1 = 1, c0 = 0;
  st_t s1, s2, sr;
  st_arr_t ta, tb, tr;
  st_t ea [2], eb [2], er [2];
  st_t qa [$], qb [$], qr [$];
  mix_t m1, m2, mr;
  nest_t n1, n2, nr;
  string sa [2][2], sb [2][2], srr [2][2];

  initial begin
    $display("param %p", SA);
    s1 = '{1, 2}; s2 = '{1, 3};
    sr = c1 ? s1 : s2; $display("struct 1: %p", sr);
    sr = c0 ? s1 : s2; $display("struct 0: %p", sr);
    sr = cx ? s1 : s2; $display("struct x: %p", sr);
    sr = cx ? s1 : s1; $display("struct x same: %p", sr);
    ta = '{'{4'h1, 4'h2}, '{4'h3, 4'h4}};
    tb = '{'{4'h1, 4'h2}, '{4'h3, 4'h5}};
    tr = cx ? ta : tb; $display("typedef array x: %p", tr);
    ea = ta; eb = tb;
    er = c1 ? ea : eb; $display("array 1: %p", er);
    er = cx ? ea : eb; $display("array x: %p", er);
    qa = '{s1, s2}; qb = '{s1, s1};
    qr = cx ? qa : qb; $display("queue x: %p", qr);
    qb.push_back(s1);
    qr = cx ? qa : qb; $display("queue x sizes: %p", qr);
    m1 = '{1, "a", 1.5}; m2 = '{1, "a", 1.5};
    mr = cx ? m1 : m2; $display("mixed same: %p", mr);
    m2.s = "b";
    mr = cx ? m1 : m2; $display("mixed x: %p", mr);
    n1.a = 1; n1.in = '{1, "a", 1.5};
    n2.a = 1; n2.in = '{1, "a", 2.5};
    nr = cx ? n1 : n2; $display("nested x: %p", nr);
    n2.in.r = 1.5;
    nr = cx ? n1 : n2; $display("nested same: %p", nr);
    sa = '{'{"a", "b"}, '{"c", "d"}};
    sb = '{'{"a", "x"}, '{"c", "d"}};
    srr = c0 ? sa : sb; $display("string 2d 0: %p", srr);
    srr = cx ? sa : sb; $display("string 2d x: %p", srr);
  end
endmodule
