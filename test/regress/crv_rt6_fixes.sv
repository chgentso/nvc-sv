// Regression tests for CRV fixes (RT6-2b, RT6-3..RT6-12).
module crv_rt6_fixes;

  // RT6-11: deep nested randomize() (> 16 levels)
  class nest_r;
    rand int x;
    int depth;
    function void pre_randomize();
      if (depth > 0) begin
        nest_r inner = new;
        inner.depth = depth - 1;
        if (!inner.randomize() with { x inside {[1:5]}; })
          $fatal(1, "RT6-11 nested randomize failed at depth %0d", depth);
      end
    endfunction
  endclass

  // RT6-5: wide (>64b) dist bounds on narrow (<=64b) target
  class dist_wide_bound_c;
    rand bit [7:0] x;
    constraint c {
      x dist { 128'h1_0000_0000_0000_0005 :/ 50, 8'd7 :/ 50 };
    }
  endclass

  // RT6-9: narrow/wide OOB bit-select and indexed part-select
  class oob_sel_c;
    rand bit [7:0] v;
    rand int idx;
    rand bit [83:0] widx;
    rand bit [0:7] asc;
    constraint c {
      v == 8'hff;
      idx == 259;
      widx == 84'h1_0000_0000_0000_0000_0003;
      v[idx] == 1'b0;
      v[widx] == 1'b0;
      v[idx +: 2] == 2'b00;
      asc == 8'b1010_0101;
    }
  endclass

  // RT6-12: foreach soft on resizable rand queue with single-element override
  class foreach_soft_c;
    rand bit [7:0] q[$];
    constraint c_sz { q.size() == 5; }
    constraint c_soft { foreach (q[i]) soft q[i] == 8'h42; }
    constraint c_ovr { q[0] == 8'hff; }
  endclass

  // RT6-2b: >64-bit randc exact cycle without repeats across 10 cycles
  class wide_randc_c;
    randc bit [64:0] c;
    constraint k { c inside {65'h0, 65'h1_0000_0000_0000_0000}; }
  endclass

  // RT6-3: >16-bit randc with domain > 4096 completes full cycle without dup
  class big_randc_c;
    randc bit [16:0] r;
    constraint k { r inside {[0:4096]}; }
  endclass

  // RT6-4: wide := range span >= 2^63 must not overflow to <= 0 and drop
  class wide_dist_span_c;
    rand bit [79:0] x;
    constraint c {
      x dist { [80'h0 : 80'h1_0000_0000_0000_0000] := 1,
               80'h2_0000_0000_0000_0000 := 1 };
    }
  endclass

  // RT6-6: dynamic dist with constant := range scales by cardinality
  class dyn_dist_pv_c;
    rand bit [7:0] x;
    rand bit [7:0] y;
    constraint c {
      y == 8'd200;
      x dist { [0:99] := 1, y := 1 };
    }
  endclass

  // RT6-7: unsigned >= 2^63 and >64-bit positive dist weights
  class big_weight_c;
    rand bit [7:0] x;
    localparam bit [63:0] BIGW = 64'h8000_0000_0000_0000;
    constraint c {
      x dist { 8'd1 :/ BIGW, 8'd2 :/ 64'd1 };
    }
  endclass

  class wide_weight_c;
    rand bit [7:0] x;
    localparam bit [79:0] WW = 80'h1_0000_0000_0000_0000;
    constraint c {
      x dist { 8'd3 :/ WW, 8'd4 :/ 80'd1 };
    }
  endclass

  // RT6-8: dynamic weights on wide dist preserve range bounds
  class wide_dyn_w_c;
    rand bit [79:0] x;
    rand bit [7:0] w;
    constraint c {
      w inside {[1:10]};
      x dist { [80'd10 : 80'd20] :/ w, 80'd99 :/ 1 };
    }
  endclass

  // RT6-10: nested resizable dynamic array inside rand unpacked struct
  typedef struct {
    rand bit [7:0] d[][];
  } st_nest_t;

  class struct_nest_c;
    rand st_nest_t s;
    constraint k {
      s.d.size() == 2;
      foreach (s.d[i]) s.d[i].size() == i + 2;
    }
  endclass

  initial begin
    // RT6-11
    begin
      automatic nest_r nr = new;
      nr.depth = 22;
      if (!nr.randomize() with { x == 3; })
        $fatal(1, "RT6-11 root randomize failed");
    end

    // RT6-5
    begin
      automatic dist_wide_bound_c dw = new;
      repeat (16) begin
        if (!dw.randomize()) $fatal(1, "RT6-5 randomize failed");
        if (dw.x !== 8'd7) $fatal(1, "RT6-5 x=%0d", dw.x);
      end
    end

    // RT6-9
    begin
      automatic oob_sel_c os = new;
      automatic int bi = 0;
      if (!os.randomize()) $fatal(1, "RT6-9 randomize failed");
      if (os.v !== 8'hff) $fatal(1, "RT6-9 v=%h", os.v);
      if (!std::randomize(bi) with { bi inside {[0:7]}; os.asc[bi +: 2] == 2'b10; })
        $fatal(1, "RT6-9 asc +: randomize failed");
      if (os.asc[bi +: 2] !== 2'b10)
        $fatal(1, "RT6-9 asc[%0d+:2]=%b", bi, os.asc[bi +: 2]);
    end

    // RT6-12
    begin
      automatic foreach_soft_c fs = new;
      if (!fs.randomize()) $fatal(1, "RT6-12 randomize failed");
      if (fs.q.size() != 5) $fatal(1, "RT6-12 size=%0d", fs.q.size());
      if (fs.q[0] !== 8'hff) $fatal(1, "RT6-12 q[0]=%h", fs.q[0]);
      for (int i = 1; i < 5; i++) begin
        if (fs.q[i] !== 8'h42)
          $fatal(1, "RT6-12 q[%0d]=%h (expected 42)", i, fs.q[i]);
      end
    end

    // RT6-2b
    begin
      automatic wide_randc_c wr = new;
      for (int cyc = 0; cyc < 10; cyc++) begin
        automatic bit [64:0] a, b;
        if (!wr.randomize()) $fatal(1, "RT6-2b randomize a failed cyc=%0d", cyc);
        a = wr.c;
        if (!wr.randomize()) $fatal(1, "RT6-2b randomize b failed cyc=%0d", cyc);
        b = wr.c;
        if (a == b) $fatal(1, "RT6-2b repeated %h in cycle %0d", a, cyc);
      end
    end

    // RT6-3
    begin
      automatic big_randc_c br = new;
      automatic bit seen [0:4096];
      for (int i = 0; i <= 4096; i++) seen[i] = 1'b0;
      for (int i = 0; i <= 4096; i++) begin
        if (!br.randomize()) $fatal(1, "RT6-3 randomize failed at %0d", i);
        if (br.r > 4096) $fatal(1, "RT6-3 out of range %0d", br.r);
        if (seen[br.r]) $fatal(1, "RT6-3 duplicate %0d at step %0d", br.r, i);
        seen[br.r] = 1'b1;
      end
    end

    // RT6-4
    begin
      automatic wide_dist_span_c ws = new;
      automatic int in_rng = 0;
      repeat (20) begin
        if (!ws.randomize()) $fatal(1, "RT6-4 randomize failed");
        if (ws.x <= 80'h1_0000_0000_0000_0000) in_rng++;
      end
      if (in_rng < 10) $fatal(1, "RT6-4 in_rng=%0d/20", in_rng);
    end

    // RT6-6
    begin
      automatic dyn_dist_pv_c dd = new;
      automatic int in_rng = 0;
      repeat (200) begin
        if (!dd.randomize()) $fatal(1, "RT6-6 randomize failed");
        if (dd.x <= 8'd99) in_rng++;
        else if (dd.x !== 8'd200) $fatal(1, "RT6-6 bad x=%0d", dd.x);
      end
      if (in_rng < 180) $fatal(1, "RT6-6 in_rng=%0d/200 (expected >=180)", in_rng);
    end

    // RT6-7
    begin
      automatic big_weight_c bw = new;
      automatic wide_weight_c ww = new;
      repeat (20) begin
        if (!bw.randomize()) $fatal(1, "RT6-7 bw randomize failed");
        if (bw.x !== 8'd1) $fatal(1, "RT6-7 bw x=%0d", bw.x);
        if (!ww.randomize()) $fatal(1, "RT6-7 ww randomize failed");
        if (ww.x !== 8'd3) $fatal(1, "RT6-7 ww x=%0d", ww.x);
      end
    end

    // RT6-8
    begin
      automatic wide_dyn_w_c wdw = new;
      automatic bit seen_mid = 1'b0;
      repeat (40) begin
        if (!wdw.randomize()) $fatal(1, "RT6-8 randomize failed");
        if (!((wdw.x >= 80'd10 && wdw.x <= 80'd20) || wdw.x == 80'd99))
          $fatal(1, "RT6-8 bad x=%0d", wdw.x);
        if (wdw.x >= 80'd11 && wdw.x <= 80'd20)
          seen_mid = 1'b1;
      end
      if (!seen_mid) $fatal(1, "RT6-8 never picked inside [11:20]");
    end

    // RT6-10
    begin
      automatic struct_nest_c sn = new;
      if (!sn.randomize()) $fatal(1, "RT6-10 randomize failed");
      if (sn.s.d.size() != 2) $fatal(1, "RT6-10 outer size=%0d", sn.s.d.size());
      if (sn.s.d[0].size() != 2 || sn.s.d[1].size() != 3)
        $fatal(1, "RT6-10 inner sizes=%0d,%0d", sn.s.d[0].size(), sn.s.d[1].size());
    end

    $display("PASSED");
    $finish;
  end

endmodule
