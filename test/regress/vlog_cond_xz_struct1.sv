// The conditional operator with an x or z condition (IEEE 1800-2017
// 11.4.11) on unpacked unions and on unpacked structures with members of
// class, dynamic array, queue and associative array types: equal operands
// are kept and differing ones give the default value of the type (null
// handle, empty arrays, Table 7-1).

class item;
   int v;
   function new(int v); this.v = v; endfunction
endclass

module vlog_cond_xz_struct1;
   typedef union { int i; logic [7:0] b; } u_t;
   typedef union { logic [7:0] b; int i; } u4_t;
   typedef union { int i; string s; } us_t;
   typedef union { int i; real r; } ureal_t;
   typedef union tagged { int I; logic [7:0] B; } tu_t;
   typedef struct { int n; item h; } sc_t;
   typedef struct { int n; int d[]; } sd_t;
   typedef struct { int n; byte q[$]; } sq_t;
   typedef struct { int n; string a[int]; } sa_t;
   typedef struct { item h; int d[]; int q[$]; int a[string]; } sall_t;
   typedef struct { logic [3:0] k; sall_t in; } snest_t;

   logic cx = 1'bx, cz = 1'bz, c1 = 1, c0 = 0;
   int   err = 0;

   u_t   u1, u2, ur;
   u4_t  u41, u42, u4r;
   us_t  us1, us2, usr;
   ureal_t ur1, ur2, urr;
   tu_t  t1, t2, tr;
   sc_t  c_1, c_2, c_r;
   sd_t  d1, d2, dr;
   sq_t  q1, q2, qr;
   sa_t  a1, a2, ar;
   sall_t l1, l2, lr;
   snest_t n1, n2, nr;
   sd_t  da1[], da2[], dar[];

   item  h1 = new(1), h2 = new(2);

   task check(bit ok, string what);
      if (!ok) begin
         err++;
         $error("%s", what);
      end
   endtask

   initial begin
      // Unpacked unions
      u1.i = 5; u2.i = 5;
      ur.i = 77;
      ur = cx ? u1 : u2; check(ur.i == 5, "union same x");
      ur = cz ? u1 : u2; check(ur.i == 5, "union same z");
      u2.i = 6;
      ur = c1 ? u1 : u2; check(ur.i == 5, "union c=1");
      ur = c0 ? u1 : u2; check(ur.i == 6, "union c=0");
      ur = cx ? u1 : u2; check(ur.i == 0, "union differ x");
      ur.i = 9;
      ur = cz ? u1 : u2; check(ur.i == 0, "union differ z");

      u41.b = 8'h5a; u42.b = 8'h5a;
      u4r = cx ? u41 : u42; check(u4r.b === 8'h5a, "union4 same x");
      u42.b = 8'h5b;
      u4r = cx ? u41 : u42; check(u4r.b === 8'hxx, "union4 differ x");

      ur1.i = 5; ur2.i = 5;
      urr = cx ? ur1 : ur2; check(urr.i == 5, "union real same x");
      ur2.i = 6;
      urr = cz ? ur1 : ur2; check(urr.i == 0, "union real differ z");

      us1.i = 3; us1.s = "hi"; us2.i = 3; us2.s = "hi";
      usr = cx ? us1 : us2; check(usr.i == 3 && usr.s == "hi", "union str same x");
      us2.s = "lo";
      usr = cz ? us1 : us2; check(usr.i == 0 && usr.s == "", "union str differ z");

      t1 = tagged I 3; t2 = tagged I 3;
      tr = cx ? t1 : t2;
      check(tr matches tagged I .*, "tagged same x tag");
      check(tr.I == 3, "tagged same x value");
      t2 = tagged B 8'h3;
      tr = c0 ? t1 : t2; check(tr.B == 8'h3, "tagged c=0");
      tr = cz ? t1 : t2;
      check(!(tr matches tagged I .*) && !(tr matches tagged B .*),
            "tagged differ z");

      // Class handle member
      c_1 = '{1, h1}; c_2 = '{1, h1};
      c_r = cx ? c_1 : c_2; check(c_r.n == 1 && c_r.h == h1, "class same x");
      c_2.h = h2;
      c_r = c0 ? c_1 : c_2; check(c_r.h == h2, "class c=0");
      c_r = cx ? c_1 : c_2; check(c_r.n == 0 && c_r.h == null, "class differ x");
      c_r = '{4, h1};
      c_r = cz ? c_1 : c_2; check(c_r.n == 0 && c_r.h == null, "class differ z");

      // Dynamic array member
      d1.n = 2; d1.d = '{1, 2, 3};
      d2.n = 2; d2.d = '{1, 2, 3};
      dr = cx ? d1 : d2; check(dr.n == 2 && dr.d == '{1, 2, 3}, "dyn same x");
      d2.d[2] = 4;
      dr = c1 ? d1 : d2; check(dr.d[2] == 3, "dyn c=1");
      dr = cx ? d1 : d2; check(dr.n == 0 && dr.d.size() == 0, "dyn differ x");
      d2.d = '{1, 2};
      dr = d1;
      dr = cz ? d1 : d2; check(dr.n == 0 && dr.d.size() == 0, "dyn size z");

      // Queue member
      q1.n = 1; q1.q = '{8'h1, 8'h2};
      q2.n = 1; q2.q = '{8'h1, 8'h2};
      qr = cz ? q1 : q2; check(qr.n == 1 && qr.q.size() == 2, "queue same z");
      q2.q.push_back(8'h3);
      qr = c0 ? q1 : q2; check(qr.q.size() == 3, "queue c=0");
      qr = cx ? q1 : q2; check(qr.n == 0 && qr.q.size() == 0, "queue differ x");

      // Associative array member
      a1.n = 3; a1.a[1] = "one"; a1.a[7] = "seven";
      a2.n = 3; a2.a[7] = "seven"; a2.a[1] = "one";
      ar = cx ? a1 : a2;
      check(ar.n == 3 && ar.a.num() == 2 && ar.a[7] == "seven", "assoc same x");
      a2.a[7] = "SEVEN";
      ar = c1 ? a1 : a2; check(ar.a[7] == "seven", "assoc c=1");
      ar = cz ? a1 : a2;
      check(ar.n == 0 && ar.a.num() == 0 && !ar.a.exists(1), "assoc value z");
      a2.a[7] = "seven"; a2.a[8] = "eight";
      ar = cx ? a1 : a2; check(ar.n == 0 && ar.a.num() == 0, "assoc keys x");
      a2.a.delete(8); a2.a.delete(1); a2.a[2] = "one";
      ar = cx ? a1 : a2; check(ar.a.num() == 0, "assoc key differ x");

      // All of them, also nested in another structure
      l1.h = h1; l1.d = '{5}; l1.q = '{6, 7}; l1.a["k"] = 8;
      l2 = l1;
      lr = cx ? l1 : l2;
      check(lr.h == h1 && lr.d == '{5} && lr.q.size() == 2 && lr.a["k"] == 8,
            "all same x");
      l2.q[1] = 9;
      lr = cx ? l1 : l2;
      check(lr.h == null && lr.d.size() == 0 && lr.q.size() == 0
            && lr.a.num() == 0, "all differ x");
      n1.k = 4'h5; n1.in = l1;
      n2.k = 4'h5; n2.in = l1;
      nr = cz ? n1 : n2; check(nr.k == 4'h5 && nr.in.h == h1, "nested same z");
      n2.in.h = h2;
      nr = cz ? n1 : n2;
      check(nr.k === 4'bxxxx && nr.in.h == null && nr.in.q.size() == 0,
            "nested differ z");

      // Dynamic arrays of such structures are combined element by element
      da1 = new [2]; da2 = new [2];
      da1[0] = d1; da1[1] = d1;
      da2[0] = d1; da2[1] = d2;
      dar = cx ? da1 : da2;
      check(dar.size() == 2 && dar[0].n == 2 && dar[0].d.size() == 3
            && dar[1].n == 0 && dar[1].d.size() == 0, "array of struct x");

      if (err == 0) $display("PASSED");
   end
endmodule
