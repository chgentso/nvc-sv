module crash36;
   typedef union tagged { int a; } u_t;
   u_t u;
   if (u matches tagged a .v) begin : g
      function int f;
         return 1;
      endfunction
   end
endmodule
