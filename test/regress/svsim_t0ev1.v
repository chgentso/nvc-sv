// A net driven by a continuous assignment to x when the simulation starts
// has no event then (the event control of an always block reading it does
// not fire), one driven to a value with a 0 or 1 bit has, also when svsim
// runs the blocks.
module svsim_t0ev1_tab #(parameter [3:0] INIT = 4'h0)
  (output o, input i0, i1);
  reg o_r;
  assign o = o_r;

  function lookup(input [3:0] tab, input a, input b);
    begin
      if ((a ^ b) === 1'bx)
        lookup = (&tab || ~|tab) ? tab[0] : 1'bx;
      else
        lookup = tab[{b, a}];
    end
  endfunction

  always @(i0 or i1)
    o_r = lookup(INIT, i0, i1);
endmodule

module svsim_t0ev1;
  reg x;
  reg one = 1'b1;
  wire w, k, o1, o2, o3, o4;

  svsim_t0ev1_tab #(4'ha) u0 (w, x, x);        // x until x changes
  svsim_t0ev1_tab #(4'h0) u1 (o1, x, w);       // Constant 0 table
  svsim_t0ev1_tab #(4'h0) u2 (o2, w, w);
  svsim_t0ev1_tab #(4'hf) u3 (k, one, one);    // Not x at time zero?
  svsim_t0ev1_tab #(4'h6) u4 (o3, k, w);
  svsim_t0ev1_tab #(4'hf) u5 (o4, k, k);

  always @(o1 or o2 or o3 or o4)
    $display("%0t o1=%b o2=%b o3=%b o4=%b", $time, o1, o2, o3, o4);

  initial begin
    #5 x = 0;
    #5 x = 1;
    #5 one = 0;
    #5 $finish;
  end
endmodule
