// A released element of a net array takes the value of its own continuous
// assignment at once, also when another continuous assignment writes the
// other element and the writer already ran while the element was forced
// (an earlier release in the same time step settled it)

module svsim_release2;
  logic [7:0] s;
  wire [3:0] p[2], q[2];

  pipe u(.src(s[3:0]), .o(p));
  pipe v(.src(s[7:4]), .o(q));

  initial begin
    s = 8'h21;
    #1 $display("%0t %h %h %h %h", $time, p[0], p[1], q[0], q[1]);
    force u.a[0] = 4'h9;
    force v.a[0] = 4'hc;
    s = 8'h43;
    #1 $display("%0t %h %h %h %h", $time, p[0], p[1], q[0], q[1]);
    s = 8'h65;
    release u.a[0];
    release v.a[0];
    #1 $display("%0t %h %h %h %h", $time, p[0], p[1], q[0], q[1]);
    $finish;
  end
endmodule

module pipe(input logic [3:0] src, output wire [3:0] o[2]);
  wire [3:0] a[2];
  assign a[0] = src;
  assign a[1] = o[0];
  assign o = a;
endmodule
