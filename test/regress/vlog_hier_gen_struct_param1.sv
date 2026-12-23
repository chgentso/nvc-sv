// Test hierarchical member access on a packed-struct localparam inside a
// module instantiated within a generate-for loop, where a struct field depends
// on $bits() of a parameterized interface typedef.
package cfg_pkg;
  typedef struct packed {
    int unsigned width;
    int unsigned extra;
  } cfg_t;
endpackage

interface payload_if #(parameter int N = 4);
  typedef struct packed {
    logic [N-1:0] data;
    logic [3:0]   tag;
  } beat_t;
endinterface

module tile #(parameter int N = 4);
  payload_if #(N) pif ();
  typedef pif.beat_t beat_t;
  localparam cfg_pkg::cfg_t my_cfg = '{ width: $bits(beat_t), extra: N + 10 };
endmodule

module cluster #(parameter int COUNT = 3, parameter int N = 8);
  payload_if #(N) pif ();
  typedef pif.beat_t beat_t;
  localparam cfg_pkg::cfg_t my_cfg = '{ width: $bits(beat_t), extra: 99 };

  genvar g;
  generate
    for (g = 0; g < COUNT; g++) begin : gen_t
      tile #(N + g * 4) u_tile ();
    end
  endgenerate
endmodule

module vlog_hier_gen_struct_param1;
  cluster #(3, 8) u_cl ();

  initial begin
    if (u_cl.my_cfg.width !== 12 || u_cl.my_cfg.extra !== 99) $stop;
    if (u_cl.gen_t[0].u_tile.my_cfg.width !== 12 || u_cl.gen_t[0].u_tile.my_cfg.extra !== 18) $stop;
    if (u_cl.gen_t[1].u_tile.my_cfg.width !== 16 || u_cl.gen_t[1].u_tile.my_cfg.extra !== 22) $stop;
    if (u_cl.gen_t[2].u_tile.my_cfg.width !== 20 || u_cl.gen_t[2].u_tile.my_cfg.extra !== 26) $stop;
    $display("PASSED");
  end
endmodule
