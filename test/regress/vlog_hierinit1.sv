// Unpacked arrays with an initialiser containing a hierarchical reference
module hierinit1_copy;
   reg [7:0] mem [0:65535] = vlog_hierinit1.init;
endmodule

module hierinit1_keyed;
   bit [7:0] mem [0:15] = '{1: vlog_hierinit1.k, 3: 8'h77, default: 8'h11};
endmodule

module hierinit1_small;
   logic [3:0] mem [2] = '{vlog_hierinit1.k[3:0], vlog_hierinit1.k[7:4]};
endmodule

module vlog_hierinit1;
   reg [7:0] init [0:65535] = '{1: 8'h5a, 2: 8'h6b, 40000: 8'h7c,
                                default: 8'hxx};
   bit [7:0] k = 8'h5a;
   hierinit1_copy u1();
   hierinit1_keyed u2();
   hierinit1_small u3();
   initial begin
      #1;
      $display("copy %h %h %h %h %h", u1.mem[0], u1.mem[1], u1.mem[2],
               u1.mem[40000], u1.mem[65535]);
      $display("keyed %h %h %h %h", u2.mem[0], u2.mem[1], u2.mem[3],
               u2.mem[15]);
      $display("small %h %h", u3.mem[0], u3.mem[1]);
   end
endmodule
