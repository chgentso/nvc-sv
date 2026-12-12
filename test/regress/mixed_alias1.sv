module jmp_pe (.A(w), .B(w));
  inout w;
  wire w;
endmodule

module jmp_al (inout wire A, inout wire B);
  alias A = B;
endmodule

module sub_cat (input logic en, input logic [1:0] d,
                inout wire [1:0] ab, output wire [1:0] obs);
  assign ab = en ? d : 2'bzz;
  assign obs = ab;
endmodule

module wrap_cat (input logic en, input logic [1:0] d,
                 inout wire a, inout wire b, output wire [1:0] obs);
  sub_cat u (.en(en), .d(d), .ab({a, b}), .obs(obs));
endmodule
