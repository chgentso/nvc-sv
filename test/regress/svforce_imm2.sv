// Immediate force and release on variables and expression forces
// (IEEE 1800-2017 10.6, 10.6.1, 10.6.2): plain variables, continuous-assigned
// variables, procedural assign/deassign, unpacked real variables with NBAs,
// and continuous re-evaluation of expression RHS.
`timescale 1ns/1ns
module svforce_imm2;
  int errs = 0;

  logic [7:0] r = 8'h11;
  logic [7:0] a = 8'h05, b = 8'h02;
  logic [7:0] v_cont;
  assign v_cont = a + b;
  logic [7:0] v_pca = 8'h00;

  real r_real = 1.0;
  real a_real = 2.0;
  real c_real;
  assign c_real = a_real + 1.0;

  logic [7:0] ed = 8'hFF;
  wire  [7:0] ew = ed;
  logic [7:0] er = 8'h11;

  int vc_ev = 0;
  always @(v_cont) vc_ev++;

  task automatic chk8(string msg, logic [7:0] got, logic [7:0] exp);
    if (got !== exp) begin
      $error("%s: got %h expected %h", msg, got, exp);
      errs++;
    end
  endtask

  initial begin
    #1;
    // 1. Plain variable (with and without later assignment)
    force r = 8'hAA;
    chk8("force r", r, 8'hAA);
    r = 8'h55;
    chk8("assign r while forced", r, 8'hAA);
    force r = 8'hBB;
    chk8("reforce r", r, 8'hBB);
    release r;
    chk8("release r immediate", r, 8'hBB);
    #1;
    chk8("release r kept", r, 8'hBB);
    r = 8'h77;
    chk8("assign r after release", r, 8'h77);

    // 2. Variable driven by continuous assignment
    force v_cont = 8'hCC;
    chk8("force v_cont", v_cont, 8'hCC);
    a = 8'h10;
    #1;
    chk8("v_cont held", v_cont, 8'hCC);
    vc_ev = 0;
    force v_cont = 8'hCD;
    chk8("reforce v_cont", v_cont, 8'hCD);
    #0;
    if (vc_ev !== 1) begin $error("reforce v_cont events=%0d expected 1", vc_ev); errs++; end
    release v_cont;
    chk8("release v_cont immediate", v_cont, 8'h12);

    // 3. Variable with active procedural assign
    assign v_pca = a + 8'h01;
    #1;
    chk8("proc assign v_pca", v_pca, 8'h11);
    force v_pca = 8'hDD;
    chk8("force v_pca", v_pca, 8'hDD);
    a = 8'h20;
    #1;
    chk8("v_pca held", v_pca, 8'hDD);
    release v_pca;
    #0;
    chk8("release v_pca re-establishes assign", v_pca, 8'h21);
    deassign v_pca;
    chk8("deassign v_pca keeps value", v_pca, 8'h21);

    // 4. Unpacked real variable with NBA overridden by force, plus cont-assign real
    r_real <= 2.0;
    force r_real = 5.0;
    if (r_real != 5.0) begin $error("force r_real=%f", r_real); errs++; end
    #1;
    if (r_real != 5.0) begin $error("r_real held=%f", r_real); errs++; end
    release r_real;
    if (r_real != 5.0) begin $error("release r_real immediate=%f", r_real); errs++; end
    #1;
    if (r_real != 5.0) begin $error("release r_real kept=%f", r_real); errs++; end

    force c_real = 9.0;
    if (c_real != 9.0) begin $error("force c_real=%f", c_real); errs++; end
    a_real = 4.0;
    #1;
    if (c_real != 9.0) begin $error("c_real held=%f", c_real); errs++; end
    release c_real;
    if (c_real != 5.0) begin $error("release c_real immediate=%f", c_real); errs++; end

    // 5. Force of an expression continuously re-evaluated while forced
    a = 8'h03; b = 8'h04;
    #1;
    force ew = a + b;
    chk8("force expr ew", ew, 8'h07);
    a = 8'h10;
    #0;
    chk8("expr ew tracks a", ew, 8'h14);
    b = 8'h20;
    #1;
    chk8("expr ew tracks b", ew, 8'h30);
    release ew;
    chk8("release expr ew immediate", ew, 8'hFF);
    a = 8'h50;
    #1;
    chk8("ew stays driver after release", ew, 8'hFF);

    force er = a ^ b;
    chk8("force expr er", er, 8'h70);
    a = 8'h55;
    #0;
    chk8("expr er tracks a", er, 8'h75);
    release er;
    chk8("release expr er keeps value", er, 8'h75);
    a = 8'h00;
    #1;
    chk8("er stops tracking after release", er, 8'h75);

    if (errs == 0) $display("PASSED");
    $finish;
  end
endmodule
