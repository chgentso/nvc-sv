// Drive strengths of gate primitives and of delayed continuous assignments
// resolve against the pull of another driver on the same net
`timescale 1ns/1ps
module vlog_gate_strength;
  reg r = 0;
  supply0 g0;
  wire a, b, c, d, f, h, i, j, k, l, m;
  wire #2 e = r;

  // Strong drivers beat a pull
  assign #1 a = r;
  assign #(1,2) b = r;
  assign #(1,2,3) c = r;
  assign #(1:2:3, 2:3:4) d = r;
  assign (strong1, weak0) #1 f = r;
  assign (supply1, supply0) #1 h = r;
  // Weak drivers lose to it, equal strengths conflict
  assign (weak1, weak0) #1 i = r;
  assign (pull1, pull0) #1 j = r;
  buf (strong0, strong1) #2 k0 (k, r);
  buf (weak0, weak1) #2 l0 (l, r);
  and (strong0, strong1) m0 (m, r, r);

  buf (pull1, pull0) pa (a, g0);
  buf (pull1, pull0) pb (b, g0);
  buf (pull1, pull0) pc (c, g0);
  buf (pull1, pull0) pd (d, g0);
  buf (pull1, pull0) pe (e, g0);
  buf (pull1, pull0) pf (f, g0);
  buf (pull1, pull0) ph (h, g0);
  buf (pull1, pull0) pi (i, g0);
  buf (pull1, pull0) pj (j, g0);
  buf (pull1, pull0) pk (k, g0);
  buf (pull1, pull0) pl (l, g0);
  buf (pull1, pull0) pm (m, g0);

  // The gate drives a pull0 whatever the strength of its input
  wire n, o;
  buf (pull1, pull0) bn (n, g0);
  buf (weak1, weak0) bo (o, g0);

  wire [11:0] all = {a, b, c, d, e, f, h, i, j, k, l, m};

  initial begin
    #5;
    if (n !== 1'b0 || o !== 1'b0) begin
      $display("FAIL: n=%b o=%b", n, o);
      $finish;
    end
    r = 1;
    #10;
    if (all !== 12'b11111110x101) begin
      $display("FAIL: %b", all);
      $finish;
    end
    r = 0;
    #10;
    if (all !== 12'd0) begin
      $display("FAIL: %b", all);
      $finish;
    end
    $display("PASSED");
  end
endmodule
