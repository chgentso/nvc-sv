class helper;
  static function int create();
    return 3;
  endfunction
endclass

class user;
  function int helper();
    return 1;
  endfunction
  function int run();
    return helper::create();
  endfunction
endclass

module cmpb_scopename1;
  initial begin
    automatic user u = new;
    $display("%0d", u.run());
  end
endmodule
