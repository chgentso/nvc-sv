// Immediate force and release on nets (IEEE 1800-2017 10.6.2):
// continuous assignments, multi-driver nets, gates, undriven nets,
// bit/part-selects, concatenations, and reads right after force/release.
`timescale 1ns/1ns
module svforce_imm1;
  int errs = 0;

  logic [7:0] d = 8'h12;
  wire  [7:0] w;
  assign w = d + 8'h01;

  logic d1 = 1'b1, d2 = 1'bz;
  wire w_tri;
  assign w_tri = d1;
  assign w_tri = d2;

  logic g1 = 1'b1, g2 = 1'b1;
  wire w_gate;
  and u_and(w_gate, g1, g2);

  wire w_undrv;

  logic o1 = 1'b0, o2 = 1'b1;
  wor w_or;
  assign w_or = o1;
  assign w_or = o2;

  logic a1 = 1'b0, a2 = 1'b1;
  wand w_and;
  assign w_and = a1;
  assign w_and = a2;

  logic [7:0] pd = 8'h12;
  wire  [7:0] pw = pd;
  logic [3:0] va = 4'h1, vb = 4'h2;
  wire  [3:0] wa = pd[7:4], wb = pd[3:0];

  int w_ev = 0;
  always @(w) w_ev++;

  task automatic chk8(string msg, logic [7:0] got, logic [7:0] exp);
    if (got !== exp) begin
      $error("%s: got %h expected %h", msg, got, exp);
      errs++;
    end
  endtask

  task automatic chk1(string msg, logic got, logic exp);
    if (got !== exp) begin
      $error("%s: got %b expected %b", msg, got, exp);
      errs++;
    end
  endtask

  initial begin
    #1;
    chk8("init w", w, 8'h13);
    chk1("init tri", w_tri, 1'b1);
    chk1("init gate", w_gate, 1'b1);
    chk1("init undrv", w_undrv, 1'bz);
    chk1("init wor", w_or, 1'b1);
    chk1("init wand", w_and, 1'b0);

    // Net driven by continuous assignment: immediate force and release
    force w = 8'hAA;
    chk8("force w", w, 8'hAA);
    d = 8'h30;
    #1;
    chk8("w held while forced", w, 8'hAA);
    w_ev = 0;
    force w = 8'hBB;
    chk8("reforce w", w, 8'hBB);
    #0;
    if (w_ev !== 1) begin $error("reforce events=%0d expected 1", w_ev); errs++; end
    release w;
    chk8("release w immediate", w, 8'h31);

    // Multi-driver tri-state net (conflict resolves to x immediately)
    force w_tri = 1'b0;
    chk1("force w_tri", w_tri, 1'b0);
    d2 = 1'b0;
    #1;
    chk1("w_tri held", w_tri, 1'b0);
    release w_tri;
    chk1("release w_tri conflict", w_tri, 1'bx);

    d2 = 1'bz;
    #1;
    force w_tri = 1'b0;
    chk1("force w_tri 2", w_tri, 1'b0);
    release w_tri;
    chk1("release w_tri 1+z", w_tri, 1'b1);

    // Gate output
    force w_gate = 1'b0;
    chk1("force w_gate", w_gate, 1'b0);
    release w_gate;
    chk1("release w_gate", w_gate, 1'b1);

    // Undriven wire returns to z immediately
    force w_undrv = 1'b1;
    chk1("force w_undrv", w_undrv, 1'b1);
    release w_undrv;
    chk1("release w_undrv", w_undrv, 1'bz);

    // wor / wand multi-driver nets
    force w_or = 1'b0;
    chk1("force w_or", w_or, 1'b0);
    release w_or;
    chk1("release w_or", w_or, 1'b1);

    force w_and = 1'b1;
    chk1("force w_and", w_and, 1'b1);
    release w_and;
    chk1("release w_and", w_and, 1'b0);

    // Constant part-select and bit-select on a vector net
    force pw[3:0] = 4'hA;
    chk8("force pw[3:0]", pw, 8'h1A);
    pd = 8'h34;
    #1;
    chk8("pd=34 while pw[3:0] forced", pw, 8'h3A);
    force pw[7] = 1'b1;
    chk8("force pw[7]", pw, 8'hBA);
    release pw[3:0];
    chk8("release pw[3:0]", pw, 8'hB4);
    release pw[7];
    chk8("release pw[7]", pw, 8'h34);

    force pw[5:2] = 4'hF;
    chk8("force pw[5:2]", pw, 8'h3C);
    release pw;
    chk8("release whole pw", pw, 8'h34);

    // Concatenation force/release on variables and nets
    force {va, vb} = 8'h9E;
    chk8("force {va,vb}", {va, vb}, 8'h9E);
    release {va, vb};
    chk8("release {va,vb}", {va, vb}, 8'h9E);

    force {wa, wb} = 8'h76;
    chk8("force {wa,wb}", {wa, wb}, 8'h76);
    release {wa, wb};
    chk8("release {wa,wb}", {wa, wb}, 8'h34);

    if (errs == 0) $display("PASSED");
    $finish;
  end
endmodule
