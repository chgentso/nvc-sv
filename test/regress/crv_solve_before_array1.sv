// Test solve ... before when the after-target is an array element or a
// member of an unpacked-struct array element (IEEE 1800-2017 18.5.10).
module crv_solve_before_array1;
  typedef struct {
    rand bit [15:0] val;
    rand bit        flag;
  } item_t;

  class box_c;
    rand item_t items[];
    rand bit    zero_all;

    function new();
      items = new[4];
    endfunction

    constraint c_order {
      foreach (items[i]) {
        solve zero_all before items[i].val, items[i].flag;
        zero_all -> items[i].val == 0;
        zero_all -> items[i].flag == 1;
      }
    }
  endclass

  class arr_c;
    rand bit [15:0] a[];
    rand bit        mode;

    function new();
      a = new[4];
    endfunction

    constraint c_arr {
      foreach (a[i]) {
        solve mode before a[i];
        mode -> a[i] == 16'h1234;
      }
    }
  endclass

  initial begin
    automatic box_c b = new();
    automatic arr_c r = new();
    automatic int zcnt = 0;
    automatic int mcnt = 0;

    for (int t = 0; t < 100; t++) begin
      if (!b.randomize()) $fatal(1, "box randomize failed");
      if (b.zero_all) begin
        zcnt++;
        foreach (b.items[i]) begin
          if (b.items[i].val !== 16'd0 || b.items[i].flag !== 1'b1)
            $fatal(1, "box implication violated");
        end
      end
    end
    if (zcnt < 20 || zcnt > 80)
      $fatal(1, "unexpected zero_all count=%0d", zcnt);

    for (int t = 0; t < 100; t++) begin
      if (!r.randomize()) $fatal(1, "arr randomize failed");
      if (r.mode) begin
        mcnt++;
        foreach (r.a[i]) begin
          if (r.a[i] !== 16'h1234)
            $fatal(1, "arr implication violated");
        end
      end
    end
    if (mcnt < 20 || mcnt > 80)
      $fatal(1, "unexpected mode count=%0d", mcnt);

    $display("PASSED");
  end
endmodule
