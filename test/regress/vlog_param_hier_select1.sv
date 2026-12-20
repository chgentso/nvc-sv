// Hierarchical selection of pattern-valued and concatenated array/struct parameters
// Expected values: IEEE 1800-2017 6.20.2, 10.9, 10.10, 23.8
typedef struct packed {
  int unsigned id_bits;
  int unsigned data_bits;
} vhps_cfg_t;

interface vhps_if #(
  parameter vhps_cfg_t CFG = '{id_bits: 4, data_bits: 32},
  parameter int BASE = 10
);
  parameter int ARR[2] = '{BASE, BASE + 1};
  typedef logic [CFG.id_bits-1:0] id_t;
  id_t id;
endinterface

module vhps_sub #(
  parameter int unsigned VAL[2] = '{11, 22},
  parameter int N = 2,
  parameter int unsigned NVAL[N] = '{default: 0},
  parameter int RNG[3:4] = '{33, 44}
);
endmodule

module vhps_wrap (vhps_if bus);
  localparam int ID_W = $bits(bus.id);
  localparam int A0 = bus.ARR[0];
  localparam int A1 = bus.ARR[1];
  localparam int C_ID = bus.CFG.id_bits;
  localparam int C_DATA = bus.CFG.data_bits;
  initial begin
    #1;
    if (ID_W !== 6 || C_ID !== 6 || C_DATA !== 64)
      $error("cfg: ID_W=%0d C_ID=%0d C_DATA=%0d", ID_W, C_ID, C_DATA);
    else if (A0 !== 20 || A1 !== 21)
      $error("arr: A0=%0d A1=%0d", A0, A1);
    else
      $display("WRAP_OK");
  end
endmodule

module vlog_param_hier_select1;
  localparam vhps_cfg_t MY_CFG = '{id_bits: 6, data_bits: 64};
  localparam int ELEM = 99;

  vhps_if #(.CFG(MY_CFG), .BASE(20)) u_if ();
  vhps_wrap u_wrap (.bus(u_if));

  vhps_sub u_def ();
  vhps_sub #(.VAL('{55, 66})) u_pat ();
  vhps_sub #(.VAL({32'd77, 32'd88}), .N(3), .NVAL({32'd1, 32'd2, ELEM})) u_cat ();

  int i = 1;
  int errs = 0;

  initial begin
    #2;
    if (u_def.VAL[0] !== 11 || u_def.VAL[1] !== 22 || u_def.VAL[i] !== 22) begin
      $error("u_def.VAL"); errs++;
    end
    if (u_def.RNG[3] !== 33 || u_def.RNG[4] !== 44) begin
      $error("u_def.RNG"); errs++;
    end
    if (u_pat.VAL[0] !== 55 || u_pat.VAL[1] !== 66) begin
      $error("u_pat.VAL"); errs++;
    end
    if (u_cat.VAL[0] !== 77 || u_cat.VAL[1] !== 88) begin
      $error("u_cat.VAL"); errs++;
    end
    if (u_cat.NVAL[0] !== 1 || u_cat.NVAL[1] !== 2 || u_cat.NVAL[2] !== 99) begin
      $error("u_cat.NVAL"); errs++;
    end
    if (errs == 0)
      $display("PASSED");
  end
endmodule
