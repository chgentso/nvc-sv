// Partial net aliases and inout port expressions with selects/concatenations
// (IEEE 1800-2017 10.11 and 23.2.2.1).
module portexpr_io(.P({a, b}), .Q(c[1:0]));
  inout [1:0] a, b;
  inout [3:0] c;
  wire [1:0] a, b;
  wire [3:0] c;
  assign c[3:2] = 2'b10;
endmodule

module vlog_alias2;
  // 1. Inout port expressions with concat and part-select
  wire [3:0] ext_p;
  wire [1:0] ext_q;
  reg ep_en = 0, eq_en = 0;
  reg [3:0] ep_d = 4'h0;
  reg [1:0] eq_d = 2'b00;
  assign (strong0, strong1) ext_p = ep_en ? ep_d : 4'bz;
  assign (weak0, weak1)     ext_q = eq_en ? eq_d : 2'bz;
  portexpr_io u_pe(.P(ext_p), .Q(ext_q));

  reg pe_a_en = 0, pe_c_en = 0;
  reg [1:0] pe_a_d = 2'b00, pe_c_d = 2'b00;
  assign (pull0, pull1)     u_pe.a = pe_a_en ? pe_a_d : 2'bz;
  assign (strong0, strong1) u_pe.c[1:0] = pe_c_en ? pe_c_d : 2'bz;

  // 2. Partial alias: a[3:0] = b[7:4] (a[7:4] and b[3:0] remain independent)
  wire [7:0] pa, pb;
  alias pa[3:0] = pb[7:4];
  reg [7:0] pa_d = 8'hA5;
  reg [3:0] pb_lo_d = 4'h3;
  reg pa_lo_en = 1, pb_hi_en = 0;
  reg [3:0] pb_hi_d = 4'hC;
  assign pa[7:4] = pa_d[7:4];
  assign (weak0, weak1)     pa[3:0] = pa_lo_en ? pa_d[3:0] : 4'bz;
  assign (strong0, strong1) pb[7:4] = pb_hi_en ? pb_hi_d : 4'bz;
  assign pb[3:0] = pb_lo_d;

  // 3. Concatenation alias: {hi, lo} = wide
  wire [3:0] hi, lo;
  wire [7:0] wide;
  alias {hi, lo} = wide;
  reg [3:0] hi_d = 4'h9;
  reg [3:0] lo_d = 4'h6;
  assign hi = hi_d;
  assign lo = lo_d;

  // 4. Multi-operand partial alias: m1[3:0] = m2[3:0] = m3[3:0]
  wire [5:0] m1, m2, m3;
  alias m1[3:0] = m2[3:0] = m3[3:0];
  reg m1_en = 1;
  reg [3:0] m1_d = 4'hE;
  assign m1[3:0] = m1_en ? m1_d : 4'bz;
  assign m1[5:4] = 2'b01;
  assign m2[5:4] = 2'b10;
  assign m3[5:4] = 2'b11;

  // 5. Overlapping / chained partial ranges
  wire [7:0] o1, o2, o3;
  alias o1[5:2] = o2[3:0];
  alias o2[2:0] = o3[2:0];
  reg [3:0] o1_d = 4'b1011;
  assign o1[5:2] = o1_d;

  // 6. Same-net non-self-overlapping partial aliases
  wire [7:0] s1;
  alias s1[3:0] = s1[7:4];
  reg [3:0] s1_d = 4'hD;
  assign s1[3:0] = s1_d;

  wire [5:0] s2;
  alias s2[3:0] = s2[5:2];
  reg s2_0 = 1'b1, s2_1 = 1'b0;
  assign s2[0] = s2_0;
  assign s2[1] = s2_1;

  // 7. Bit-reversed concatenation alias
  wire [3:0] rev_a, rev_b;
  alias {rev_a[0], rev_a[1], rev_a[2], rev_a[3]} = rev_b[3:0];
  reg [3:0] rev_d = 4'b1101;
  assign rev_b = rev_d;

  // 8. Nested concatenation alias
  wire [1:0] na;
  wire nb, nc;
  wire [3:0] nd;
  alias {na[1:0], {nb, nc}} = nd[3:0];
  assign nd = 4'b1010;

  // 9. Partial alias inside a generate loop
  wire [3:0] ga, gb;
  genvar gi;
  generate
    for (gi = 0; gi < 4; gi = gi + 1) begin : g
      alias ga[gi] = gb[3 - gi];
    end
  endgenerate
  reg [3:0] ga_d = 4'b1001;
  assign ga = ga_d;

  initial begin
    #1;
    // Port expressions
    ep_en = 1; ep_d = 4'b1011;
    eq_en = 1; eq_d = 2'b01;
    #1;
    if (u_pe.a !== 2'b10 || u_pe.b !== 2'b11)
      $fatal(1, "portexpr concat mismatch: a=%b b=%b", u_pe.a, u_pe.b);
    if (u_pe.c !== 4'b1001 || ext_q !== 2'b01)
      $fatal(1, "portexpr select mismatch: c=%b q=%b", u_pe.c, ext_q);

    // Pull on u_pe.a vs strong on ext_p (strong wins), then release ext_p -> pull wins
    pe_a_en = 1; pe_a_d = 2'b01;
    #1;
    if (ext_p[3:2] !== 2'b10 || u_pe.a !== 2'b10)
      $fatal(1, "portexpr strong vs pull mismatch: %b %b", ext_p, u_pe.a);
    ep_en = 0;
    #1;
    if (ext_p !== 4'b01zz || u_pe.a !== 2'b01 || u_pe.b !== 2'bzz)
      $fatal(1, "portexpr pull after z mismatch: %b %b %b", ext_p, u_pe.a, u_pe.b);

    // Strong on u_pe.c[1:0] overrides weak on ext_q
    pe_c_en = 1; pe_c_d = 2'b11;
    #1;
    if (ext_q !== 2'b11 || u_pe.c !== 4'b1011)
      $fatal(1, "portexpr c->q override mismatch: q=%b c=%b", ext_q, u_pe.c);
    pe_c_en = 0;
    #1;
    if (ext_q !== 2'b01 || u_pe.c !== 4'b1001)
      $fatal(1, "portexpr c->z fallback mismatch: q=%b c=%b", ext_q, u_pe.c);

    // Partial alias pa[3:0] = pb[7:4]
    if (pa !== 8'hA5 || pb !== 8'h53)
      $fatal(1, "partial alias init mismatch: pa=%h pb=%h", pa, pb);
    pb_hi_en = 1;
    #1;
    if (pa !== 8'hAC || pb !== 8'hC3)
      $fatal(1, "partial alias strong override mismatch: pa=%h pb=%h", pa, pb);
    pb_hi_en = 0;
    #1;
    if (pa !== 8'hA5 || pb !== 8'h53)
      $fatal(1, "partial alias z fallback mismatch: pa=%h pb=%h", pa, pb);

    // Force whole pa -> pb[7:4] changes, pb[3:0] unaffected!
    force pa = 8'h1F;
    #0;
    if (pa !== 8'h1F || pb !== 8'hF3)
      $fatal(1, "partial alias force pa mismatch: pa=%h pb=%h", pa, pb);
    release pa;
    #0;
    if (pa !== 8'hA5 || pb !== 8'h53)
      $fatal(1, "partial alias release pa mismatch: pa=%h pb=%h", pa, pb);

    // Force single bit pb[5] (= pa[1])
    force pb[5] = 1'b1;
    #0;
    if (pa !== 8'hA7 || pb !== 8'h73)
      $fatal(1, "partial alias bit force mismatch: pa=%h pb=%h", pa, pb);
    release pa[1];
    #0;
    if (pa !== 8'hA5 || pb !== 8'h53)
      $fatal(1, "partial alias bit release mismatch: pa=%h pb=%h", pa, pb);

    // Concat alias
    if (wide !== 8'h96)
      $fatal(1, "concat alias mismatch: %h", wide);
    force wide = 8'h3C;
    #0;
    if (hi !== 4'h3 || lo !== 4'hC)
      $fatal(1, "concat alias force mismatch: hi=%h lo=%h", hi, lo);
    release wide;
    #0;
    if (hi !== 4'h9 || lo !== 4'h6 || wide !== 8'h96)
      $fatal(1, "concat alias release mismatch: %h %h %h", hi, lo, wide);

    // Multi-operand partial alias
    if (m1 !== 6'b011110 || m2 !== 6'b101110 || m3 !== 6'b111110)
      $fatal(1, "multi-op partial mismatch: %b %b %b", m1, m2, m3);
    m1_en = 0;
    #1;
    if (m1[3:0] !== 4'bzzzz || m2[3:0] !== 4'bzzzz || m3[3:0] !== 4'bzzzz)
      $fatal(1, "multi-op partial z mismatch: %b %b %b", m1, m2, m3);

    // Overlapping/chained partial ranges
    if (o2[3:0] !== 4'b1011 || o3[2:0] !== 3'b011)
      $fatal(1, "chained partial mismatch: o2=%b o3=%b", o2, o3);

    // Same-net disjoint & overlapping partial aliases
    if (s1 !== 8'hDD)
      $fatal(1, "same-net disjoint mismatch: %h", s1);
    if (s2 !== 6'b010101)
      $fatal(1, "same-net overlapping mismatch: %b", s2);

    // Bit-reversed concat
    if (rev_a !== 4'b1011)
      $fatal(1, "bit-reversed mismatch: %b", rev_a);

    // Nested concat
    if (na !== 2'b10 || nb !== 1'b1 || nc !== 1'b0)
      $fatal(1, "nested concat mismatch: %b %b %b", na, nb, nc);

    // Generate loop partial alias
    if (gb !== 4'b1001)
      $fatal(1, "gen partial mismatch: %b", gb);
    ga_d = 4'b1100;
    #1;
    if (gb !== 4'b0011)
      $fatal(1, "gen partial update mismatch: %b", gb);

    $display("PASSED");
    $finish;
  end
endmodule
