// Separate specializations of a parameterized base class with width expressions
class base_pair #(
  type FIRST_T = int,
  type SECOND_T = FIRST_T
);
  typedef FIRST_T base_t;
  FIRST_T first;
  SECOND_T second;
endclass

class chain_base #(
  int N = 1
) extends base_pair #(logic [N-1:0]);
  typedef FIRST_T chained_t;
endclass

class chain_13 extends chain_base #(13);
  chained_t v13;
endclass

module vlog_class_spec_width1;
  chain_13 c13;
  base_pair #(chain_base #(17)::base_t, base_pair #(logic [10:0])::FIRST_T) p;

  initial begin
    c13 = new;
    p = new;
    if ($bits(c13.v13) != 13) $fatal(1, "v13=%0d", $bits(c13.v13));
    if ($bits(p.first) != 17) $fatal(1, "first=%0d", $bits(p.first));
    if ($bits(p.second) != 11) $fatal(1, "second=%0d", $bits(p.second));
    $display("PASSED");
  end
endmodule
