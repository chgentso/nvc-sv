typedef enum logic [1:0] {
  S_IDLE = 2'b00,
  S_RUN  = 2'b01,
  S_DONE = 2'b10
} state_e;

typedef struct packed {
  logic [3:0] hi;
  bit   [3:0] lo;
} ps_t;

typedef struct {
  int         x;
  logic [3:0] y;
} inner_s;

typedef struct {
  bit          b1;
  bit   [7:0]  b8;
  bit   [71:0] wide2;
  logic [7:0]  l8;
  logic [79:0] wide4;
  integer      ig;
  state_e      st;
  ps_t         ps;
  real         r;
  shortreal    sr;
  inner_s      sub;
  logic [7:0]  arr[2];
  int          q[$];
  logic [7:0]  after_q;
} full_s;

typedef union tagged {
  void Empty;
  int  Val;
  real Flt;
} tagged_u;

typedef union {
  inner_s sub;
  real    r;
} untagged_u;

module wave_vlog_struct1;
  full_s     s;
  tagged_u   tu;
  untagged_u uu;

  initial begin
    s.b1      = 1'b1;
    s.b8      = 8'h5a;
    s.wide2   = 72'h12_3456_789a_bcde_f012;
    s.l8      = 8'b10xz_0101;
    s.wide4   = {16'hdead, 64'h0123_4567_89ab_cdef};
    s.ig      = 32'sd42;
    s.st      = S_IDLE;
    s.ps      = '{ hi: 4'ha, lo: 4'h5 };
    s.r       = 1.5;
    s.sr      = 2.25;
    s.sub.x   = 10;
    s.sub.y   = 4'h3;
    s.arr[0]  = 8'h11;
    s.arr[1]  = 8'h22;
    s.q.push_back(99);
    s.after_q = 8'hcc;

    tu = tagged Empty;
    uu.sub.x = 7;
    uu.sub.y = 4'h5;

    #5;
    s.b8      = 8'ha5;
    s.wide2   = 72'hfe_dcba_9876_5432_10ff;
    s.l8      = 8'bxxxx_zzzz;
    s.wide4   = {16'hzzxx, 64'hffff_0000_aaaa_5555};
    s.st      = S_RUN;
    s.r       = 3.25;
    s.sub.y   = 4'h9;
    s.arr[1]  = 8'h33;
    s.after_q = 8'hdd;
    tu        = tagged Val 123;
    uu.r      = 4.5;

    #5;
    s.st      = S_DONE;
    tu        = tagged Flt 6.75;
    #1;
    $finish;
  end
endmodule
