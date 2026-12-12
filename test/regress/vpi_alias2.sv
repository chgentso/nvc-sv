module pe_vpi(.P({x, y}), .Q(z[1:0]));
  inout [1:0] x, y;
  inout [3:0] z;
  wire [1:0] x, y;
  wire [3:0] z;
  assign z[3:2] = 2'b10;
endmodule

module vpi_alias2;
  wire [7:0] a, b;
  alias a[3:0] = b[7:4];
  reg [3:0] a_hi = 4'hA, a_lo = 4'h5, b_lo = 4'h3;
  assign a[7:4] = a_hi;
  assign a[3:0] = a_lo;
  assign b[3:0] = b_lo;

  wire [3:0] ep;
  wire [1:0] eq;
  reg [3:0] ep_d = 4'b1100;
  reg [1:0] eq_d = 2'b01;
  assign ep = ep_d;
  assign eq = eq_d;
  pe_vpi u(.P(ep), .Q(eq));

  initial begin
    #2;
    a_lo = 4'h9;
    ep_d = 4'b0110;
    #2;
    force a[3:0] = 4'hF;
    #2;
    release b[7:4];
    #2;
    $finish;
  end
endmodule
