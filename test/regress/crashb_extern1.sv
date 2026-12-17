// A method defined outside of its class after a module which follows
// the class declaration
class crashb_c;
   extern function int get();
endclass

module crashb_extern1;
endmodule

function int crashb_c::get();
   return 1;
endfunction
