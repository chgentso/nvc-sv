// Two ports of a module which are the same net (IEEE 1800-2017 23.2.2.1/23.3.3):
// chains, wrapper hierarchy, generate loops, strengths, z, vector split drivers,
// force/release, and same-net jumper.
module aliasv(.PLUS(w), .MINUS(w));
  inout w;
  wire w;
endmodule

module aliasv8(.PLUS(w), .MINUS(w));
  inout [7:0] w;
  wire [7:0] w;
endmodule

module wrap_alias(inout x, inout y);
  aliasv u(.PLUS(x), .MINUS(y));
endmodule

module vlog_portexpr3;
  // 1. Chain: a - b - c with strengths and z
  wire a, b, c;
  reg ea = 0, da = 0, eb = 0, db = 0, ec = 0, dc = 0;
  assign (strong0, strong1) a = ea ? da : 1'bz;
  assign (weak0, weak1)     b = eb ? db : 1'bz;
  assign (pull0, pull1)     c = ec ? dc : 1'bz;
  aliasv u1(.PLUS(a), .MINUS(b));
  aliasv u2(.PLUS(b), .MINUS(c));

  wire ra = a, rb = b, rc = c;
  reg sa, sb, sc;
  always @* begin
    sa = a;
    sb = b;
    sc = c;
  end

  // 2. Multi-level wrapper
  wire wx, wy;
  reg ewx = 0, dwx = 0, ewy = 0, dwy = 0;
  assign wx = ewx ? dwx : 1'bz;
  assign wy = ewy ? dwy : 1'bz;
  wrap_alias uw(.x(wx), .y(wy));

  // 3. Generate loop chain: gw[0] - gw[1] - gw[2] - gw[3]
  wire [3:0] gw;
  reg eg0 = 0, dg0 = 0, eg3 = 0, dg3 = 0;
  assign gw[0] = eg0 ? dg0 : 1'bz;
  assign gw[3] = eg3 ? dg3 : 1'bz;
  genvar i;
  generate
    for (i = 0; i < 3; i = i + 1) begin : g
      aliasv u(.PLUS(gw[i]), .MINUS(gw[i+1]));
    end
  endgenerate

  // 4. Vector port aliasing with split drivers & single-bit force/release
  wire [7:0] va, vb;
  reg [3:0] lo_d = 4'hA;
  reg [3:0] hi_d = 4'h5;
  assign va[3:0] = lo_d;
  assign vb[7:4] = hi_d;
  aliasv8 uv(.PLUS(va), .MINUS(vb));

  // 5. Same-net port-expr collapsing (jumper to same wire)
  wire self_w;
  reg self_d = 1;
  assign self_w = self_d;
  aliasv uself(.PLUS(self_w), .MINUS(self_w));

  initial begin
    #1;
    if (a !== 1'bz || b !== 1'bz || c !== 1'bz || ra !== 1'bz || rb !== 1'bz || rc !== 1'bz)
      $fatal(1, "init z mismatch: %b %b %b", a, b, c);

    eb = 1; db = 1;
    #1;
    if (a !== 1'b1 || b !== 1'b1 || c !== 1'b1 || u1.w !== 1'b1 || u2.w !== 1'b1)
      $fatal(1, "weak1 mismatch: %b %b %b %b %b", a, b, c, u1.w, u2.w);
    if (ra !== 1'b1 || rb !== 1'b1 || rc !== 1'b1 || sa !== 1'b1 || sb !== 1'b1 || sc !== 1'b1)
      $fatal(1, "weak1 reader mismatch");

    ec = 1; dc = 0;
    #1;
    if (a !== 1'b0 || b !== 1'b0 || c !== 1'b0)
      $fatal(1, "pull0 vs weak1 mismatch: %b %b %b", a, b, c);

    ea = 1; da = 1;
    #1;
    if (a !== 1'b1 || b !== 1'b1 || c !== 1'b1)
      $fatal(1, "strong1 override mismatch: %b %b %b", a, b, c);

    // Release strong1 -> z (must not latch stale 1) -> pull0 wins
    ea = 0;
    #1;
    if (a !== 1'b0 || b !== 1'b0 || c !== 1'b0)
      $fatal(1, "stale value after strong->z: %b %b %b", a, b, c);

    ec = 0;
    #1;
    if (a !== 1'b1 || b !== 1'b1 || c !== 1'b1)
      $fatal(1, "stale value after pull->z: %b %b %b", a, b, c);

    eb = 0;
    #1;
    if (a !== 1'bz || b !== 1'bz || c !== 1'bz)
      $fatal(1, "stale value after all->z: %b %b %b", a, b, c);

    ec = 1; dc = 1;
    #1;
    force b = 1'b0;
    #0;
    if (a !== 1'b0 || b !== 1'b0 || c !== 1'b0 || u1.w !== 1'b0)
      $fatal(1, "force b mismatch: %b %b %b %b", a, b, c, u1.w);
    release b;
    #0;
    if (a !== 1'b1 || b !== 1'b1 || c !== 1'b1)
      $fatal(1, "release b mismatch: %b %b %b", a, b, c);

    force u1.w = 1'b0;
    #0;
    if (a !== 1'b0 || b !== 1'b0 || c !== 1'b0)
      $fatal(1, "force u1.w mismatch: %b %b %b", a, b, c);
    release c;
    #0;
    if (a !== 1'b1 || b !== 1'b1 || c !== 1'b1)
      $fatal(1, "release c mismatch: %b %b %b", a, b, c);

    ewx = 1; dwx = 1;
    #1;
    if (wx !== 1'b1 || wy !== 1'b1)
      $fatal(1, "wrapper wx->wy mismatch: %b %b", wx, wy);
    ewx = 0; ewy = 1; dwy = 0;
    #1;
    if (wx !== 1'b0 || wy !== 1'b0)
      $fatal(1, "wrapper wy->wx mismatch: %b %b", wx, wy);

    eg0 = 1; dg0 = 1;
    #1;
    if (gw !== 4'b1111)
      $fatal(1, "gen chain 1 mismatch: %b", gw);
    eg0 = 0; eg3 = 1; dg3 = 0;
    #1;
    if (gw !== 4'b0000)
      $fatal(1, "gen chain 0 mismatch: %b", gw);
    eg0 = 1; dg0 = 1;
    #1;
    if (gw !== 4'bxxxx)
      $fatal(1, "gen chain x mismatch: %b", gw);

    if (va !== 8'h5A || vb !== 8'h5A)
      $fatal(1, "vec split mismatch: %h %h", va, vb);
    force va[2] = 1'b1;
    #0;
    if (va !== 8'h5E || vb !== 8'h5E)
      $fatal(1, "vec bit force mismatch: %h %h", va, vb);
    release vb[2];
    #0;
    if (va !== 8'h5A || vb !== 8'h5A)
      $fatal(1, "vec bit release mismatch: %h %h", va, vb);

    if (self_w !== 1'b1)
      $fatal(1, "self jumper mismatch: %b", self_w);

    $display("PASSED");
    $finish;
  end
endmodule
