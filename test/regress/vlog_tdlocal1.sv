// An automatic variable of an unpacked array type declared with a typedef
// initialised from an array held as a vector or as separate reals
module vlog_tdlocal1_dut(input logic [3:0] k, output logic [3:0] o0, o1);
  typedef logic [3:0] larr_t[2];
  larr_t a;
  assign a[0] = 4'b0011;
  assign a[1] = k;
  always_comb begin
    automatic larr_t t = a;
    o0 = t[0];
    o1 = t[1];
  end
endmodule

module vlog_tdlocal1;
  typedef int iarr_t[2];
  typedef logic [3:0] larr_t[3];
  typedef real rarr_t[2];
  typedef string sarr_t[2];
  iarr_t ia = '{1, 2};
  larr_t la = '{4'h1, 4'h2, 4'h3};
  rarr_t ra = '{1.5, 2.5};
  sarr_t sa = '{"a", "b"};
  int fa[2] = '{5, 6};
  logic c = 0;
  logic [3:0] k = 4'b1100;
  wire [3:0] o0, o1;

  vlog_tdlocal1_dut d(.*);

  initial begin
    automatic iarr_t i1 = ia;
    automatic iarr_t i2 = fa;
    automatic iarr_t i3 = c ? fa : ia;
    automatic larr_t l1 = la;
    automatic rarr_t r1 = ra;
    automatic sarr_t s1 = sa;
    automatic iarr_t i4;
    i4 = c ? ia : fa;
    ia[0] = 9;
    $display("int: %p %p %p %p", i1, i2, i3, i4);
    $display("logic: %p", l1);
    $display("real: %p", r1);
    $display("string: %p", s1);
    #1 $display("k=%b: %b %b", k, o0, o1);
    k = 4'b0101;
    #1 $display("k=%b: %b %b", k, o0, o1);
  end
endmodule
