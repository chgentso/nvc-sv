// CRV fixes: wide/64-bit randc keys and unsigned 64-bit dist upper bound.
module compat0321_crv1;

  class wide_c;
    randc bit [64:0] c;
    constraint k { c inside {65'h0, 65'h1_0000_0000_0000_0000}; }
  endclass

  class full64_c;
    randc bit [63:0] d;
    constraint k { d inside {64'h0, 64'hffff_ffff_ffff_ffff}; }
  endclass

  class dist8_c;
    rand bit [7:0] x;
    constraint c { x dist { 0 :/ 50, [1:$] :/ 50 }; }
  endclass

  initial begin
    automatic int seen0 = 0, seen1 = 0;
    automatic int full0 = 0, full1 = 0;
    automatic int dist_nz = 0;
    automatic bit [63:0] x;

    repeat (4) begin
      if (!std::randomize(x) with { x dist {[0:$]};
                                    x >= 64'h8000_0000_0000_0000; })
        $fatal(1, "64-bit dist randomize failed");
      if (x < 64'h8000_0000_0000_0000)
        $fatal(1, "dist bound x=%h", x);
    end

    begin
      automatic wide_c w = new;
      automatic full64_c f = new;
      repeat (4) begin
        if (!w.randomize()) $fatal(1, "wide randomize failed");
        if (w.c == 65'h0)
          seen0++;
        else if (w.c == 65'h1_0000_0000_0000_0000)
          seen1++;
        else
          $fatal(1, "wide value %h", w.c);

        if (!f.randomize()) $fatal(1, "full64 randomize failed");
        if (f.d == 64'h0)
          full0++;
        else if (f.d == 64'hffff_ffff_ffff_ffff)
          full1++;
        else
          $fatal(1, "full64 value %h", f.d);
      end
      if (seen0 != 2 || seen1 != 2)
        $fatal(1, "wide counts %0d %0d", seen0, seen1);
      if (full0 != 2 || full1 != 2)
        $fatal(1, "full64 counts %0d %0d", full0, full1);
    end

    begin
      automatic dist8_c d8 = new;
      repeat (200) begin
        if (!d8.randomize()) $fatal(1, "dist8 randomize failed");
        if (d8.x != 0)
          dist_nz++;
      end
      if (dist_nz < 40 || dist_nz > 160)
        $fatal(1, "dist8 nonzero count %0d/200", dist_nz);
    end

    $display("PASSED");
    $finish;
  end

endmodule
