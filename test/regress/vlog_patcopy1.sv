// A member of an unpacked structure set by an assignment pattern holds a
// copy of a structure, string or queue value, not the variable it was
// read from; a class handle still refers to the same object
class vlog_patcopy1_c; int k; endclass

module vlog_patcopy1_dut(input logic [3:0] k, output logic [3:0] o0, o1);
  typedef struct { logic [3:0] f; } in_t;
  typedef struct { logic [3:0] a; in_t in; } out_t;
  in_t i1;
  out_t s;
  always_comb begin
    i1.f = k;
    s = '{4'b0001, i1};
    i1.f = 4'b0000;
    o0 = s.in.f;
    o1 = i1.f;
  end
endmodule

module vlog_patcopy1;
  typedef struct { real r; } in_t;
  typedef struct { int a; in_t in; string s; int q[$];
                   vlog_patcopy1_c h; } out_t;
  in_t x1;
  string str = "abc";
  int qq[$] = '{1, 2};
  vlog_patcopy1_c obj = new;
  out_t n1, n2;
  logic [3:0] k = 4'b1100;
  wire [3:0] o0, o1;

  vlog_patcopy1_dut d(.*);

  initial begin
    x1 = '{1.5};
    n1 = '{1, x1, str, qq, obj};
    n2 = '{a: 1, in: x1, s: str, q: qq, h: obj};
    n2.in.r = 2.0; n2.s = "zz"; n2.q[0] = 9; x1.r = 3.0; qq[1] = 7;
    n2.h.k = 5;
    $display("struct: %p %p %p", x1, n1.in, n2.in);
    $display("string: %s %s %s", str, n1.s, n2.s);
    $display("queue: %p %p %p", qq, n1.q, n2.q);
    $display("handle: %0d %0d", n1.h.k, obj.k);
    #1 $display("k=%b: %b %b", k, o0, o1);
    k = 4'b0101;
    #1 $display("k=%b: %b %b", k, o0, o1);
  end
endmodule
