module sub #(parameter int W = 5);
  typedef struct packed {
    logic [W-1:0] data;
  } [15:0] w_t;

  class holder;
    w_t w;
  endclass

  initial begin
    automatic holder h = new;
    if ($bits(w_t) !== W * 16) $fatal(1, "w_t bits=%0d", $bits(w_t));
    h.w[3].data = 5'd19;
    h.w[15].data = 5'd7;
    if (h.w[3].data !== 5'd19 || h.w[15].data !== 5'd7)
      $fatal(1, "class member mismatch");
  end
endmodule

module vlog_packed_struct_arr1;
  sub #(.W(5)) u5();

  typedef struct packed {
    struct packed {
      struct packed {
        logic [7:0] next;
        logic       load_next;
      } inner;
    } [3:0] entries;
    logic [3:0] tag;
  } reg_ctrl_t;

  reg_ctrl_t rc;

  struct packed {
    bit [3:0] hi;
    bit [3:0] lo;
  } [1:0][2:0] grid;

  union packed {
    logic [7:0] full;
    struct packed {
      logic [3:0] a;
      logic [3:0] b;
    } nib;
  } [3:0] uarr;

  initial begin
    if ($bits(reg_ctrl_t) !== 4 * 9 + 4)
      $fatal(1, "reg_ctrl_t bits=%0d", $bits(reg_ctrl_t));
    if ($bits(grid) !== 2 * 3 * 8)
      $fatal(1, "grid bits=%0d", $bits(grid));
    if ($bits(uarr) !== 4 * 8)
      $fatal(1, "uarr bits=%0d", $bits(uarr));

    rc = '0;
    rc.entries[2].inner.next = 8'ha5;
    rc.entries[2].inner.load_next = 1'b1;
    rc.tag = 4'h9;
    if (rc.entries[2].inner.next !== 8'ha5 || rc.entries[2].inner.load_next !== 1'b1
        || rc.entries[1].inner.next !== 8'h00 || rc.tag !== 4'h9)
      $fatal(1, "nested struct packed array mismatch");

    grid = '0;
    grid[1][2].hi = 4'hc;
    grid[1][2].lo = 4'h3;
    if (grid[1][2] !== 8'hc3 || grid[0][0] !== 8'h00)
      $fatal(1, "2d packed struct array mismatch");

    uarr = '0;
    uarr[2].full = 8'h5a;
    if (uarr[2].nib.a !== 4'h5 || uarr[2].nib.b !== 4'ha)
      $fatal(1, "packed union array mismatch");

    #1;
    $display("PASSED");
  end
endmodule
