// Test IEEE 1800-2017 8.25.1: bare generic class name inside its own body
// resolves to the default specialization, while explicit #(T) and Box::
// refer to the current specialization.
class Box #(type T = int, int P = 32);
  typedef Box default_t;
  typedef Box #(T, P) this_t;

  T val;

  function default_t make_default();
    default_t d = new;
    return d;
  endfunction

  function this_t make_same();
    this_t s = new;
    return s;
  endfunction

  static function int get_p();
    int P = 999;
    return Box::P;
  endfunction
endclass

module vlog_class_self_default1;
  Box d1, d2;
  Box #(logic [7:0], 8) b1, b2;

  initial begin
    d1 = new;
    b1 = new;

    d2 = d1.make_default();
    if ($bits(d2.val) !== 32) $stop;
    d2 = d1.make_same();
    if ($bits(d2.val) !== 32) $stop;

    d2 = b1.make_default();
    if ($bits(d2.val) !== 32) $stop;
    b2 = b1.make_same();
    if ($bits(b2.val) !== 8) $stop;

    if (Box#()::get_p() !== 32) $stop;
    if (Box#(logic [7:0], 8)::get_p() !== 8) $stop;

    $display("PASSED");
  end
endmodule
