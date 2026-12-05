// IEEE 1800-2017 10.6.2: force and release of members of unpacked
// structures held in memory
module vlog_force_struct1_dut;
  typedef struct { logic [7:0] q; int r; } in_t;
  typedef struct { int x; logic [3:0] y; in_t inner; int arr[3]; } s_t;
  s_t s;
  wire s_t n;
  logic [7:0] drv = 8'h10;
  assign n = '{x: 1, y: 4'h2, inner: '{q: drv, r: 7}, arr: '{1, 2, 3}};
endmodule

module vlog_force_struct1;
  typedef struct { logic [7:0] q; int r; } in_t;
  typedef struct { int x; logic [3:0] y; in_t inner; int arr[3]; } s_t;
  typedef struct { int a; logic [15:0] b; } p_t;

  vlog_force_struct1_dut dut();

  s_t v, w;
  p_t pa[2];
  logic [7:0] src = 8'h01;
  int errors = 0;

  task automatic set_y(output logic [3:0] o);
    o = 4'h9;
  endtask

  task check(string what, bit ok);
    if (!ok) begin
      $display("%s: v=%p pa=%p dut.s=%p dut.n=%p", what, v, pa, dut.s, dut.n);
      errors++;
    end
  endtask

  initial begin
    v = '{x: 1, y: 4'h1, inner: '{q: 8'h11, r: 2}, arr: '{4, 5, 6}};
    #1;
    // A member, a member of a nested structure, an element
    force v.y = 4'hc;
    force v.inner.q = src;          // Follows src while forced
    force v.arr[1] = 50;
    #1 check("force", v.y == 4'hc && v.inner.q == 8'h01 && v.arr[1] == 50);
    v.y = 0;
    v.inner.q = 8'hff;
    v.arr[1]++;
    v.arr[1] += 3;
    v.x = 99;                       // Not forced
    set_y(v.y);
    #1 check("assign", v.y == 4'hc && v.inner.q == 8'h01 && v.arr[1] == 50
             && v.x == 99);
    w = '{x: 7, y: 4'h7, inner: '{q: 8'h77, r: 77}, arr: '{7, 7, 7}};
    v = w;                          // The whole structure
    #1 check("whole", v.y == 4'hc && v.inner.q == 8'h01 && v.arr[1] == 50
             && v.x == 7 && v.inner.r == 77 && v.arr[2] == 7);
    v <= '{x: 8, y: 4'h8, inner: '{q: 8'h88, r: 88}, arr: '{8, 8, 8}};
    v.y <= 4'h3;
    #1 check("nba", v.y == 4'hc && v.inner.q == 8'h01 && v.arr[1] == 50
             && v.x == 8);
    src = 8'h42;
    #1 check("follow", v.inner.q == 8'h42);
    // A released variable keeps its value until the next assignment
    release v.y;
    release v.inner.q;
    release v.arr[1];
    #1 check("release", v.y == 4'hc && v.inner.q == 8'h42 && v.arr[1] == 50);
    v.y = 4'h5;
    v.inner.q = 8'h55;
    v.arr[1] = 55;
    src = 8'h00;
    #1 check("after", v.y == 4'h5 && v.inner.q == 8'h55 && v.arr[1] == 55);

    // A whole structure with an assignment pattern
    force v = '{x: 3, y: 4'h3, inner: '{q: src, r: 3}, arr: '{3, 3, 3}};
    #1 v.x = 4;
    v.inner = '{q: 8'h44, r: 44};
    #1 check("pattern", v.x == 3 && v.inner.q == 8'h00 && v.inner.r == 3
             && v.arr[0] == 3);
    release v;
    v.x = 4;
    #1 check("pattern release", v.x == 4 && v.y == 4'h3);

    // An element of an array of structures and a bit select of a member
    pa[1] = '{a: 1, b: 16'h1234};
    force pa[1].b[3:0] = 4'hf;
    force pa[0] = '{a: 9, b: 16'h9999};
    pa[1].b = 16'h0000;
    pa[0].a = 0;
    #1 check("array", pa[1].b == 16'h000f && pa[0].a == 9);
    release pa[1].b[3:0];
    release pa[0];
    pa[1].b = 16'h0000;
    pa[0].a = 0;
    #1 check("array release", pa[1].b == 16'h0000 && pa[0].a == 0);

    // A hierarchical name and a net which returns to its driven value
    force dut.s.x = 12;
    force dut.n.inner.q = 8'hee;
    dut.s.x = 13;
    dut.drv = 8'h20;
    #1 check("hier", dut.s.x == 12 && dut.n.inner.q == 8'hee);
    release dut.s.x;
    release dut.n.inner.q;
    #1 check("hier release", dut.s.x == 12 && dut.n.inner.q == 8'h20);
    dut.drv = 8'h30;
    #1 check("net driven", dut.n.inner.q == 8'h30);

    // A procedural continuous assignment of a member
    assign v.x = src;
    src = 8'h21;
    #1 v.x = 0;
    #1 check("assign", v.x == 33);
    deassign v.x;
    v.x = 0;
    #1 check("deassign", v.x == 0);

    if (errors == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule
