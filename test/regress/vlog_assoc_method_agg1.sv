module vlog_assoc_method_agg1;
   typedef struct {
      int x;
      int y;
   } pt_t;

   function automatic int norm2(pt_t p);
      return p.x * p.x + p.y * p.y;
   endfunction

   initial begin
      pt_t pts[int];
      pt_t empty_pts[int];
      pt_t pv[$];
      int qi[$];
      bit [199:0] wide[int];
      bit [199:0] empty_wide[int];
      bit [199:0] w;
      int empty_i[int];
      int empty_w[*];
      int r;

      // Unpacked struct elements: unique / unique_index without with-clause
      qi = empty_pts.unique_index();
      if (qi.size() !== 0) $fatal(1);

      pts[1] = pt_t'{1, 2};
      pts[3] = pt_t'{2, 4};
      pts[7] = pt_t'{1, 2};
      pts[9] = pt_t'{1, 4};

      qi = pts.unique_index();
      if (qi.size() !== 3) $fatal(1);
      pv = pts.unique();
      if (pv.size() !== 3) $fatal(1);

      pv = pts.unique(p) with (p.x);
      if (pv.size() !== 2) $fatal(1);
      qi = pts.find_first_index with (item.x == 1);
      if (qi.size() !== 1 || qi[0] !== 1) $fatal(1);
      qi = pts.find_last_index with (item.x == 1);
      if (qi.size() !== 1 || qi[0] !== 9) $fatal(1);

      pv = pts.min(p) with (p.x + p.y);
      if (pv.size() !== 1 || pv[0].x !== 1 || pv[0].y !== 2) $fatal(1);
      pv = pts.max(p) with (p.x + p.y);
      if (pv.size() !== 1 || pv[0].x !== 2 || pv[0].y !== 4) $fatal(1);

      r = pts.sum with (norm2(item));
      if (r !== (5 + 20 + 5 + 17)) $fatal(1);

      // Wide (>64-bit) array reductions
      wide = '{1: 200'h1_0000_0000_0000_0000_000c,
               2: 200'h1_0000_0000_0000_0000_000a};
      w = wide.and();
      if (w !== 200'h1_0000_0000_0000_0000_0008) $fatal(1);
      w = wide.or();
      if (w !== 200'h1_0000_0000_0000_0000_000e) $fatal(1);
      w = wide.xor();
      if (w !== 200'h0_0000_0000_0000_0000_0006) $fatal(1);

      wide = '{1: 200'd3, 2: 200'd4, 3: 200'd5};
      w = wide.sum();
      if (w !== 200'd12) $fatal(1);
      w = wide.product();
      if (w !== 200'd60) $fatal(1);

      // Empty array reductions return 0
      if (empty_i.sum() !== 0 || empty_i.product() !== 0
          || empty_i.and() !== 0 || empty_i.or() !== 0 || empty_i.xor() !== 0)
         $fatal(1);
      if (empty_w.sum() !== 0 || empty_w.product() !== 0
          || empty_w.and() !== 0 || empty_w.or() !== 0 || empty_w.xor() !== 0)
         $fatal(1);
      if (empty_wide.sum() !== 200'd0 || empty_wide.product() !== 200'd0
          || empty_wide.and() !== 200'd0)
         $fatal(1);

      $display("PASSED");
      $finish;
   end
endmodule
