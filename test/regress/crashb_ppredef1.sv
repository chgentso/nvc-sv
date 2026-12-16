// A macro whose text redefines the macro itself
`define D `define D 5

module crashb_ppredef1;
   `D
   initial $display("%0d", `D);
endmodule
