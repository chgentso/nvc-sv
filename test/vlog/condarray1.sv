module condarray1;
  typedef logic [1:0] elem_t;
  typedef elem_t arr_t[1];

  // The conditional operator with unpacked array operands is an
  // unpacked array (1800-2017 11.4.11); with an unknown condition,
  // differing elements become the Table 7-1 default (x for logic)
  function automatic bit same(input logic cond);
    arr_t a = '{2'b01};
    arr_t b = '{2'b00};
    return (cond ? a : b) === arr_t'{2'bxx};
  endfunction

  function automatic bit differ(input logic cond);
    arr_t a = '{2'b01};
    arr_t b = '{2'b00};
    return (cond ? a : b) != b;
  endfunction
endmodule
