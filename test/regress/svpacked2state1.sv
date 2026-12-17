// IEEE 1800-2017 7.2.1 and 7.3.1: a packed structure or union with a
// four-state member is four-state as a whole, but its two-state members
// read X and Z bits as zero and convert X and Z bits written to them
module svpacked2state1;
  typedef union packed { logic [7:0] l; bit [7:0] b; } u_t;
  typedef struct packed { logic [3:0] l; bit [3:0] b; } s_t;
  typedef struct packed { s_t in; logic [1:0] t; } n_t;

  logic clk = 0;
  logic [7:0] src = 8'b1x0z1010;
  u_t u, uf, ua;
  s_t s, sf;
  n_t n;

  always_ff @(posedge clk) begin
    uf.b <= src;
    sf.b <= src[6:3];
    sf.l <= src[7:4];
  end

  assign ua.b = src;

  initial begin
    u.l = 8'b1x0z1010;
    $display("%b", u.b);
    u.b = src;
    $display("%b", u.l);
    u = 8'bxxxxxxxx;
    $display("l=%b b=%b", u.l, u.b);
    s = 8'bxzxz_xz10;
    $display("s.l=%b s.b=%b s=%b", s.l, s.b, s);
    s.b = 4'bx1z0;
    $display("s=%b", s);
    u.b[3:0] = 4'bxz11;
    $display("u=%b", u);
    u.b[7] = 1'bx;
    $display("u=%b", u);
    n = 'x;
    n.in.b[2:1] = 2'bxz;
    #1 clk = 1;
    #1;
    $display("uf=%b sf=%b ua=%b", uf, sf, ua);
    $display("n=%b n.in.b=%b n.in.b[3]=%b", n, n.in.b, n.in.b[3]);
    $display("%0d %0d", uf.b == 8'b10001010, $isunknown(sf.b));
  end
endmodule
