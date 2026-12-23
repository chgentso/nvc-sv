// Test virtual interface parameterized with a type parameter (including packed
// struct member access through the virtual interface handle).
typedef struct packed {
  logic [3:0] tag;
  logic       valid;
} item_t;

interface typed_if #(parameter type T = logic, parameter int ID = 0);
  T payload;
endinterface

module vlog_vif_typeparam2;
  typed_if #(item_t, 7)       if_a ();
  typed_if #(.T(item_t), .ID(9)) if_b ();

  virtual typed_if #(item_t, 7)       vif_a = if_a;
  virtual typed_if #(.T(item_t), .ID(9)) vif_b = if_b;

  initial begin
    if_a.payload.tag   = 4'hA;
    if_a.payload.valid = 1'b1;
    if (vif_a.payload.tag !== 4'hA || vif_a.payload.valid !== 1'b1 || vif_a.ID !== 7) begin
      $display("FAILED a: tag=%h valid=%b ID=%0d", vif_a.payload.tag, vif_a.payload.valid, vif_a.ID);
      $stop;
    end

    vif_b.payload.tag   = 4'h5;
    vif_b.payload.valid = 1'b1;
    if (if_b.payload.tag !== 4'h5 || if_b.payload.valid !== 1'b1 || vif_b.ID !== 9) begin
      $display("FAILED b: tag=%h valid=%b ID=%0d", if_b.payload.tag, if_b.payload.valid, vif_b.ID);
      $stop;
    end

    $display("PASSED");
  end
endmodule
