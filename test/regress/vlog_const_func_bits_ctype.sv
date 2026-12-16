virtual class H #(parameter int W = 13, parameter int N = 3);
  typedef logic [W-1:0] word_t;
  typedef logic [$bits(word_t)-1:0][N-1:0] matrix_t;
  static function automatic matrix_t make_data();
    matrix_t result = '0;
    for (int i = 0; i < $bits(word_t); i++) result[i] = '1;
    return result;
  endfunction
endclass
module vlog_const_func_bits_ctype;
  localparam logic [34:0] SMALL = H#(7,5)::make_data();
  initial if (SMALL !== 35'h7ffffffff) $fatal(1, "bad %h", SMALL); else $display("PASSED");

endmodule
