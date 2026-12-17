// IEEE 1800-2017 7.2.1: a two-state member of a four-state packed
// structure converts X and Z to zero, also in an always_comb block of a
// module that the static engine compiles

module svpacked2state2_sub (input logic [6:0] i0, input logic [28:0] s1,
                            output logic [25:0] o, output logic [20:0] rd);
  typedef struct packed { logic signed [1:0] f0; bit [20:0] f1; logic [2:0] f2; } st_t;
  bit signed [1:0] s3;
  st_t s5, s6;
  always_comb begin
    s5 = '1;
    if (i0[0])
      s5.f1 = s3[0] ^ (s1 ^ i0);
    else
      s5.f0 = 2'b01;
  end
  always_comb begin
    s6 = 'x;
    rd = s6.f1;
  end
  assign o = s5;
endmodule

module svpacked2state2;
  logic [6:0] i0 = 1;
  logic [28:0] s1 = 'x;
  logic [25:0] o;
  logic [20:0] rd;
  svpacked2state2_sub u (.*);
  initial begin
    #1 $display("o=%b rd=%b", o, rd);
    i0 = 3;
    s1 = 29'h1;
    #1 $display("o=%b rd=%b", o, rd);
  end
endmodule
