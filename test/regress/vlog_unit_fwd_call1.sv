// Test forward $unit:: subroutine calls and chained method calls on forward
// $unit functions taking precedence over enclosing module subroutines
// (IEEE 1800-2017 23.8.1).
class u_cls;
  int v;
  function new(int x);
    v = x;
  endfunction
  function int get();
    return v;
  endfunction
endclass

module leaf;
  initial begin
    if ($unit::late_val() !== 37) begin
      $display("FAILED late_val=%0d", $unit::late_val());
      $stop;
    end
    if (make_obj(5).get() !== 15) begin
      $display("FAILED make_obj=%0d", make_obj(5).get());
      $stop;
    end
    if ($unit::make_obj(7).get() !== 17) begin
      $display("FAILED $unit::make_obj=%0d", $unit::make_obj(7).get());
      $stop;
    end
    $display("PASSED");
  end
endmodule

function int late_val();
  return 37;
endfunction

function automatic u_cls make_obj(int x);
  u_cls o = new(x + 10);
  return o;
endfunction

module vlog_unit_fwd_call1;
  class m_cls;
    function int get();
      return 999;
    endfunction
  endclass

  function automatic m_cls make_obj(int x);
    m_cls o = new;
    return o;
  endfunction

  leaf u_leaf ();
endmodule
