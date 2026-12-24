// Verify user-defined nettypes with fixed-size unpacked array typedefs and
// class-scoped resolution functions (IEEE 1800-2017 6.6.7).

typedef real real_vec_t[4];
nettype real_vec_t w_rvec;

typedef struct {
  real r;
  bit  b;
} outer_t;

function automatic outer_t resolve_fn(input outer_t drv[]);
  resolve_fn.r = 0.0;
  resolve_fn.b = 1'b0;
  foreach (drv[i])
    resolve_fn.r += drv[i].r;
endfunction

class Resolver #(parameter int W = 8);
  typedef struct {
    real          r;
    bit [W-1:0]   data;
  } item_t;

  static function item_t resolve_fn(input item_t drv[]);
    resolve_fn.r = 0.0;
    resolve_fn.data = '0;
    foreach (drv[i])
      resolve_fn.data += drv[i].data;
  endfunction
endclass

typedef Resolver#(16) Res16;
nettype Res16::item_t w_item16 with Res16::resolve_fn;

module vlog_nettype_arr_scope1;
  w_rvec   rv;
  w_item16 it;

  initial begin
    if ($bits(it.data) !== 16)
      $fatal(1, "expected 16 bits, got %0d", $bits(it.data));
    $display("PASSED");
  end
endmodule
