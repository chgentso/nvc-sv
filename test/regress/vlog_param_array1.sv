// Parameters and local parameters which are unpacked arrays of one and
// two elements, read whole, by element and with %p, and automatic
// variables and class properties of one element
package param_array1_pkg;
   localparam int pa[1] = '{31};

   function automatic int f();
      int l[1] = '{32};
      logic [7:0] m[1][1] = '{'{8'h21}};
      return l[0] + m[0][0];
   endfunction
endpackage

class param_array1_c;
   int q[1] = '{41};
endclass
typedef struct packed { logic [3:0] hi; logic [3:0] lo; } ps_t;
typedef struct { int x; logic [7:0] y; } us_t;

module param_array1_sub #(parameter int n = 1,
                          parameter int p[n] = '{default: 4},
                          parameter logic [5:0] lv[n] = '{default: 6'h2a},
                          parameter ps_t ps[1] = '{8'h12})
   ();
   localparam int lp[n] = p;

   initial begin
      #(n);
      $display("sub n=%0d p=%p lv=%p ps=%p lp=%p p0=%0d lv0=%h ps0=%h",
               n, p, lv, ps, lp, p[0], lv[0], ps[0]);
   end
endmodule

module vlog_param_array1;
   localparam int i1[1] = '{5};
   localparam int i2[2] = '{5, 6};
   parameter int pi1[1] = '{7};
   parameter int pi2[2] = '{7, 8};
   localparam int id1[1] = '{default: 9};
   localparam int ik1[3:3] = '{3: 11};
   localparam int im1[1][1] = '{'{12}};
   localparam int im2[1][2] = '{'{13, 14}};
   localparam logic [11:0] l1[1] = '{12'habc};
   localparam logic [11:0] l2[0:1] = '{12'habc, 12'h0x1};
   parameter bit [7:0] b1[1] = '{8'd9};
   localparam ps_t s1[1] = '{'{4'h3, 4'h4}};
   localparam ps_t s2[2] = '{'{4'h3, 4'h4}, 8'h56};
   localparam us_t u1[1] = '{'{x: 9, y: 8'h77}};
   localparam us_t u2[2] = '{'{x: 9, y: 8'h77}, '{1, 2}};
   localparam string str1[1] = '{"one"};
   localparam string str2[2] = '{"one", "two"};

   param_array1_sub #(.n(1), .p('{21}), .lv('{6'h11}), .ps('{8'h34})) s_1();
   param_array1_sub #(.n(2), .p('{22, 23})) s_2();
   param_array1_sub #(.n(3)) s_3();

   int copy1[1];
   int copy2[2];
   param_array1_c c;

   task automatic t();
      int a[1] = '{51};
      string s[1] = '{"s"};
      real r[1] = '{1.5};
      $display("auto %p %p %p %0d", a, s, r, param_array1_pkg::f());
   endtask

   initial begin
      copy1 = i1;
      copy2 = pi2;
      $display("int %p %p %p %p %p %p", i1, i2, pi1, pi2, id1, ik1);
      $display("int %0d %0d %0d %0d %0d %0d", i1[0], i2[1], pi1[0], id1[0],
               ik1[3], copy1[0] + copy2[1]);
      $display("multi %p %p %0d %0d", im1, im2, im1[0][0], im2[0][1]);
      $display("vec %p %p %h %h %p %0d", l1, l2, l1[0], l2[1], b1, b1[0]);
      $display("packed %p %p %h %h", s1, s2, s1[0].lo, s2[1]);
      $display("struct %p %p %0d %h", u1, u2, u1[0].x, u2[1].y);
      $display("string %p %p %s %s", str1, str2, str1[0], str2[1]);
      c = new;
      $display("other %p %p", param_array1_pkg::pa, c.q);
      t();
   end
endmodule
