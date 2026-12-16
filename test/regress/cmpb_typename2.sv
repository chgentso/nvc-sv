typedef int U;

module cmpb_typename2;
  function U;
    U = 1'b1;
  endfunction
  initial $display("%0d", U());
endmodule
