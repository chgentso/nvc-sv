// Test type(intf_port.member) resolved per specialization at elaboration
// (IEEE 1800-2017 6.23, 25.3).
interface param_if #(parameter type T = bit);
  T data;
endinterface

interface fixed_if;
  logic [11:0] bus;
  logic [3:0]  arr [0:2];
endinterface

module consumer #(parameter int EXPECT_BITS) (
  param_if p_if,
  fixed_if f_if,
  output int ok
);
  localparam type t_data = type(p_if.data);
  localparam type t_bus  = type(f_if.bus);
  localparam type t_arr  = type(f_if.arr);

  t_data sample;
  t_bus  bus_copy;

  initial begin
    ok = 0;
    sample = '0;
    bus_copy = 12'h5a5;
    if ($bits(t_data) !== EXPECT_BITS) begin
      $display("FAIL: $bits(t_data)=%0d expected %0d", $bits(t_data), EXPECT_BITS);
      $stop;
    end
    if ($bits(sample) !== EXPECT_BITS) begin
      $display("FAIL: $bits(sample)=%0d expected %0d", $bits(sample), EXPECT_BITS);
      $stop;
    end
    if ($bits(t_bus) !== 12 || $bits(bus_copy) !== 12 || bus_copy !== 12'h5a5) begin
      $display("FAIL: t_bus=%0d", $bits(t_bus));
      $stop;
    end
    if ($bits(t_arr) !== 12) begin
      $display("FAIL: $bits(t_arr)=%0d expected 12", $bits(t_arr));
      $stop;
    end
    ok = 1;
  end
endmodule

module vlog_type_iface_member1;
  param_if #(.T(logic [7:0]))  if8 ();
  param_if #(.T(logic [19:0])) if20 ();
  fixed_if fix ();
  int ok1, ok2;

  consumer #(.EXPECT_BITS(8))  u1 (.p_if(if8),  .f_if(fix), .ok(ok1));
  consumer #(.EXPECT_BITS(20)) u2 (.p_if(if20), .f_if(fix), .ok(ok2));

  initial begin
    #1;
    if (ok1 === 1 && ok2 === 1)
      $display("PASSED");
    else
      $display("FAILED: ok1=%0d ok2=%0d", ok1, ok2);
  end
endmodule
