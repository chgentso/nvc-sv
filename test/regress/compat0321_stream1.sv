// Streaming concatenation fixes: bit-stream ordering and padding for queues,
// unpacked structures, fixed arrays of structures, reals, typedef slices,
// parameterized slice types, and continuous assignment targets.
module compat0321_param_slice_stream #(parameter int W = 8) (
  input  logic [2*W-1:0] din,
  output logic [2*W-1:0] dout
);
  assign dout = {<<logic [W-1:0]{din}};
endmodule

module compat0321_stream1;

  typedef logic [7:0] item;

  class slicer #(int W = 8);
    typedef logic [W-1:0] word_t;
    function automatic logic [2*W-1:0] rev(logic [2*W-1:0] d);
      return {<<word_t{d}};
    endfunction
  endclass

  typedef struct packed { logic [3:0] hi; logic [3:0] lo; } pp_t;
  typedef struct { byte a; logic [3:0] b; pp_t p; } s20_t;
  typedef struct { byte prefix; s20_t items[2]; byte suffix; } sa_t;
  typedef struct { byte prefix; byte data[2]; } arr_t;
  typedef byte row2_t[2];
  typedef struct { row2_t m[2]; } mixed_arr_t;
  typedef struct { byte tag; real r; realtime rt; real ra[2]; } real_t;
  typedef struct { byte tag; s20_t item; } small_t;

  wire [7:0] c_a, c_b;
  assign {<<8{c_a, c_b}} = 16'h1234;

  logic [15:0] p_in = 16'habcd;
  wire [15:0] p_out;
  compat0321_param_slice_stream #(8) u_ps8 (.din(p_in), .dout(p_out));

  int q[$];
  logic [31:0] v32;
  logic [63:0] v64;
  logic [128:0] wide129;
  logic [31:0] arr_bits;
  logic [31:0] mixed_bits;
  logic [55:0] sa_bits;
  logic [263:0] rs_bits;
  logic [15:0] item_slice;
  bit bitq[$];

  initial begin
    #1;
    if (c_a !== 8'h34 || c_b !== 8'h12)
      $fatal(1, "continuous stream assign %h %h", c_a, c_b);
    if (p_out !== 16'hcdab)
      $fatal(1, "param slice type stream %h", p_out);

    // Queue slice clamping and streaming without out-of-bounds access
    q = {};
    v32 = {>>{q[0:3]}};
    q = '{11};
    v32 = {>>{q[0:3]}};
    if (v32 !== 32'h0000000b) $fatal(1, "queue slice short %h", v32);
    q = '{11, 22, 33};
    v32 = {>>{q[0:3]}};
    if (v32 !== 32'h0000000b) $fatal(1, "queue slice full %h", v32);
    v32 = {>>{q[2:5]}};
    if (v32 !== 32'h00000021) $fatal(1, "queue slice offset %h", v32);

    // Wider 129-bit queue element is MSB-aligned and zero-padded on the right
    begin
      logic [128:0] qw[$];
      logic [31:0] wh, wl;
      qw = {>>{32'd12, 32'd5}};
      v64 = {>>{qw}};
      if (v64 !== 64'h0000000c00000005) $fatal(1, "wide queue %h", v64);
      {>>{wh, wl}} = qw;
      if (wh !== 32'd12 || wl !== 32'd5)
        $fatal(1, "wide queue unpack %0d %0d", wh, wl);
    end

    wide129 = {>>{32'd12, 32'd5, 32'd42, 32'd11}};
    if (wide129 !== {32'd12, 32'd5, 32'd42, 32'd11, 1'b0})
      $fatal(1, "wide129 %h", wide129);

    // Fixed-size array of unpacked structures inside an unpacked structure
    begin
      arr_t arr;
      arr = '{8'haa, '{8'h22, 8'h33}};
      arr_bits = {>>{arr}};
      if (arr_bits !== 32'haa223300) $fatal(1, "arr %h", arr_bits);
    end

    // Nested fixed array of typedef unpacked array (mixed CARRAY + UARRAY)
    begin
      mixed_arr_t ma;
      ma.m[0] = '{8'h11, 8'h22};
      ma.m[1] = '{8'h33, 8'h44};
      mixed_bits = {>>{ma}};
      if (mixed_bits !== 32'h11223344) $fatal(1, "mixed %h", mixed_bits);
      {>>{ma}} = 32'h55667788;
      if (ma.m[0][0] !== 8'h55 || ma.m[0][1] !== 8'h66
          || ma.m[1][0] !== 8'h77 || ma.m[1][1] !== 8'h88)
        $fatal(1, "mixed unpack");
    end

    begin
      sa_t sa;
      sa.prefix = 8'haa;
      sa.items[0] = '{8'h12, 4'h3, '{4'h4, 4'h5}};
      sa.items[1] = '{8'h67, 4'h8, '{4'h9, 4'ha}};
      sa.suffix = 8'hbb;
      sa_bits = {>>{sa}};
      if (sa_bits !== 56'haa123456789abb) $fatal(1, "sa pack %h", sa_bits);
      {>>{sa}} = 56'hccdef0123456dd;
      if (sa.prefix !== 8'hcc || sa.items[0].a !== 8'hde
          || sa.items[0].b !== 4'hf || sa.items[0].p !== 8'h01
          || sa.items[1].a !== 8'h23 || sa.items[1].b !== 4'h4
          || sa.items[1].p !== 8'h56 || sa.suffix !== 8'hdd)
        $fatal(1, "sa unpack");
    end

    begin
      real_t rs;
      rs.tag = 8'h42;
      rs.r = 1.0;
      rs.rt = 3.0;
      rs.ra[0] = 4.0;
      rs.ra[1] = 5.0;
      rs_bits = {>>{rs}};
      if (rs_bits !== {8'h42, $realtobits(1.0), $realtobits(3.0),
                       $realtobits(4.0), $realtobits(5.0)})
        $fatal(1, "real struct %h", rs_bits);
    end

    begin
      small_t sm;
      {>>{sm}} = 28'h1234567;
      if (sm.tag !== 8'h12 || sm.item.a !== 8'h34 || sm.item.b !== 4'h5
          || sm.item.p !== 8'h67)
        $fatal(1, "struct unpack target");
    end

    item_slice = {<<item{16'habcd}};
    if (item_slice !== 16'hcdab) $fatal(1, "item slice %h", item_slice);
    begin
      automatic slicer #(8) s8 = new;
      automatic slicer #(16) s16 = new;
      if (s8.rev(16'habcd) !== 16'hcdab) $fatal(1, "class slice 8");
      if (s16.rev(32'h12345678) !== 32'h56781234) $fatal(1, "class slice 16");
    end

    bitq = {>>{8'ha5}};
    if (bitq.size() != 8 || bitq[0] !== 1'b1 || bitq[1] !== 1'b0
        || bitq[7] !== 1'b1)
      $fatal(1, "bit queue");

    // Left-streaming unpack from a wider source reorders before consuming MSBs
    begin
      logic [3:0] dst;
      {<<1{dst}} = 5'b00001;
      if (dst !== 4'b1000) $fatal(1, "wider <<1 %b", dst);
      {<<2{dst}} = 5'b00001;
      if (dst !== 4'b0100) $fatal(1, "wider <<2 %b", dst);
      {<<3{dst}} = 5'b00001;
      if (dst !== 4'b0010) $fatal(1, "wider <<3 %b", dst);
      {<<4{dst}} = 5'b00001;
      if (dst !== 4'b0001) $fatal(1, "wider <<4 %b", dst);
      {<<5{dst}} = 5'b01101;
      if (dst !== 4'b0110) $fatal(1, "wider <<5 %b", dst);
      {>>{dst}} = 5'b01101;
      if (dst !== 4'b0110) $fatal(1, "wider >> %b", dst);
    end

    $display("PASSED");
    $finish;
  end

endmodule
