// Class-scoped typedef passed through a localparam type to a child type parameter
class cls_types #(
  parameter int W = 8
);
  typedef logic [W-1:0] word_t;
  typedef logic signed [W-1:0] sword_t;
  typedef sword_t [W-1:0] mat_t;
endclass

module cls_type_child #(
  parameter type T = logic
) (
  input T d_i
);
endmodule

module cls_type_scope #(
  parameter type C = cls_types#(8)
) ();
  C::word_t val;
  cls_type_child #(.T(C::word_t)) u_c (.d_i('0));
  initial if ($bits(val) != 8) $fatal(1, "val=%0d", $bits(val));
endmodule

module vlog_class_lparam_type1;
  localparam int W = 8;
  localparam type t_word = cls_types#(W)::word_t;
  typedef cls_types#(W)::mat_t t_mat;
  t_mat m;

  cls_type_child #(.T(t_word)) u (.d_i('0));
  cls_type_scope u_scope ();

  initial begin
    m = '0;
    if ($bits(t_word) != 8) $fatal(1, "t_word=%0d", $bits(t_word));
    if ($bits(t_mat) != 64) $fatal(1, "t_mat=%0d", $bits(t_mat));
    $display("PASSED");
  end
endmodule
