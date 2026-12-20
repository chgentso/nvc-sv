`timescale 1 ms / 1 us

module svprinttimescale_hier1;
  initial $printtimescale(mod0.m);
endmodule

`timescale 1 us / 1 ns

module mod0;
  mod1 m();
endmodule

`timescale 1 ns / 1 ps

module mod1;
endmodule
