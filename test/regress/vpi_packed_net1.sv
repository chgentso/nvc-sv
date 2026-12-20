`timescale 1ns/1ns

typedef enum logic [1:0] {
  RED   = 2'd0,
  GREEN = 2'd1
} color_e;

typedef union packed {
  logic [15:0] raw;
  struct packed {
    logic [7:0] hi;
    logic [7:0] lo;
  } halves;
} word_u;

typedef struct packed {
  logic [11:0] seq_idx;
  logic [4:0]  dst;
} pkt_t;

typedef logic [7:0] byte_t;

module vpi_packed_net1 (
  input  pkt_t   [1:0][3:0] i_pkt_arr2d,
  input  word_u  [1:0][3:0] i_union_arr2d,
  input  color_e [1:0][3:0] i_enum_arr2d,
  input  byte_t  [1:0][3:0] i_byte_arr2d,
  output pkt_t   [1:0][3:0] o_pkt_arr2d
);
  assign o_pkt_arr2d = i_pkt_arr2d;

  initial begin
    #1;
    $display("PASSED");
  end
endmodule
