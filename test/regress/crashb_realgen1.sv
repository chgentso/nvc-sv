package crashb_realgen_pkg;
   class c #(int N = 1);
      real r = 1.5e-3;
      real tiny = 1.0e-400;   // Below the smallest double: zero
      function real get();
         return r * N + tiny;
      endfunction
   endclass
endpackage

module crashb_realgen1;
   import crashb_realgen_pkg::*;
   c #(2) o;
   initial begin
      o = new;
      $display("%g", o.get());
   end
endmodule
