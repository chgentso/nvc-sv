// Copyright (C) 2026  Christos Gentsos
// Bit-stream casts between fixed-size unpacked arrays (including
// multi-dimensional and non-byte-sized elements) and integral vectors, as well
// as casts between equivalent unpacked arrays of real and class handles.
class item_c;
  int id;
endclass

module vlog_cast_unpacked1;
  typedef byte bytes_t[4];
  typedef byte bytes_desc_t[3:0];
  typedef logic [3:0] nibbles_t[2][4];
  typedef bit bits36_t[36:1];
  typedef logic [35:0] vec36_t;
  typedef real reals_t[1:2];
  typedef item_c items_t[3:2];
  typedef struct {
    shortint addr;
    logic [3:0] tag;
    byte data[2];
  } pkt_t;

  initial begin
    automatic logic [35:0] w = 36'ha_1234_5678;
    bytes_t a;
    bytes_desc_t d;
    nibbles_t n;
    pkt_t p;
    bits36_t b;
    real r[2];
    reals_t rr;
    item_c obj;
    item_c m[2];
    items_t mm;

    a = bytes_t'(w[31:0]);
    if (a[0] !== 8'h12 || a[3] !== 8'h78) $fatal(1, "bytes");
    if (int'(a) !== 32'h1234_5678) $fatal(1, "int'(bytes) got %h", int'(a));

    d = bytes_desc_t'(a);
    if (d[3] !== 8'h12 || d[0] !== 8'h78) $fatal(1, "desc");
    if (int'(d) !== 32'h1234_5678) $fatal(1, "int'(desc) got %h", int'(d));

    n = nibbles_t'(a);
    if (n[0][0] !== 4'h1 || n[0][1] !== 4'h2 || n[1][3] !== 4'h8)
      $fatal(1, "nibbles");
    if (int'(n) !== 32'h1234_5678) $fatal(1, "int'(nibbles) got %h", int'(n));

    p = '{w[35:20], w[19:16], '{w[15:8], w[7:0]}};
    b = bits36_t'(p);
    if (vec36_t'(b) !== w) $fatal(1, "vec36'(bits) got %h exp %h", vec36_t'(b), w);

    r = '{1.5, 2.25};
    rr = reals_t'(r);
    if (rr[1] != 1.5 || rr[2] != 2.25) $fatal(1, "reals");

    obj = new();
    obj.id = 77;
    m = '{obj, null};
    mm = items_t'(m);
    if (mm[3] != obj || mm[2] != null) $fatal(1, "items");
    if ($left(reals_t'(r)) !== 1) $fatal(1, "left reals");
    if ($left(items_t'(m)) !== 3) $fatal(1, "left items");

    $display("PASSED");
    $finish;
  end
endmodule
