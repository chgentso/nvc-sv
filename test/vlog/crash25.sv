module crash25;
   wire a, b;
   assign (a, b) = 1;
endmodule

module crash25b;
   wire a, b;
   not ({b}, a);
endmodule
