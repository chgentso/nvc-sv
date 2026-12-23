// Test class-local typedef declared after an extern method prototype shadowing
// an outer typedef of the same name.
typedef logic [3:0] word_t;

class Holder;
  extern static function int width_of(word_t v);
  extern static function word_t mirror(word_t v);
  typedef logic [11:0] word_t;
endclass

function int Holder::width_of(word_t v);
  return $bits(v);
endfunction

function Holder::word_t Holder::mirror(word_t v);
  return v;
endfunction

module vlog_class_fwd_typedef1;
  initial begin
    Holder::word_t res;
    if (Holder::width_of('1) !== 12) begin
      $display("FAILED: width=%0d", Holder::width_of('1));
      $stop;
    end
    res = Holder::mirror(12'hA5C);
    if (res !== 12'hA5C || $bits(res) !== 12) begin
      $display("FAILED: res=%h bits=%0d", res, $bits(res));
      $stop;
    end
    $display("PASSED");
  end
endmodule
