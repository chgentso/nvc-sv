module vlog_assoc_agg_key1;
   typedef struct {
      int a;
      int b;
   } pair_t;

   typedef int arr2_t[2];

   typedef struct {
      int tag;
      int q[$];
   } sq_t;

   typedef struct {
      int tag;
      int d[];
   } sd_t;

   typedef int q_t[$];
   typedef q_t qa_t[2];

   initial begin
      int by_pair[pair_t];
      int by_arr[arr2_t];
      int by_sq[sq_t];
      int by_sd[sd_t];
      int by_qa[qa_t];
      int by_long[longint];
      int nested[string][2];
      pair_t kp;
      arr2_t ka;
      sq_t ksq;
      sd_t ksd;
      qa_t kqa;

      // Untyped and typed struct keys in associative array pattern
      by_pair = '{pair_t'{1, 2}: 10, '{3, 4}: 20};
      if (by_pair.size() !== 2) $fatal(1);
      kp = '{1, 2};
      if (by_pair[kp] !== 10) $fatal(1);
      kp = '{3, 4};
      if (by_pair[kp] !== 20) $fatal(1);

      // Fixed unpacked array keys (typed and untyped patterns)
      by_arr = '{arr2_t'{1, 2}: 7, '{3, 4}: 8};
      if (by_arr.size() !== 2) $fatal(1);
      ka = '{1, 2};
      if (by_arr[ka] !== 7) $fatal(1);
      ka = '{3, 4};
      if (by_arr[ka] !== 8) $fatal(1);

      // Struct keys containing queues or dynamic arrays
      by_sq = '{'{tag: 1, q: '{2, 3}}: 100};
      ksq = '{1, '{2, 3}};
      if (by_sq[ksq] !== 100) $fatal(1);

      by_sd = '{'{tag: 2, d: '{4, 5}}: 200};
      ksd = '{2, '{4, 5}};
      if (by_sd[ksd] !== 200) $fatal(1);

      // Unpacked array of queues as key
      by_qa = '{'{'{1}, '{2, 3}}: 300};
      kqa = '{'{1}, '{2, 3}};
      if (by_qa[kqa] !== 300) $fatal(1);

      // Integral key evaluated in cast context of key type (IEEE 1800-2017 7.8.4)
      by_long = '{1 << 40: 42};
      if (by_long[64'h100_0000_0000] !== 42) $fatal(1);

      // Default applied recursively to array elements of associative array
      nested = '{"x": '{1, 2}, default: 5};
      if (nested["x"][0] !== 1 || nested["x"][1] !== 2) $fatal(1);
      if (nested["missing"][0] !== 5 || nested["missing"][1] !== 5) $fatal(1);

      $display("PASSED");
      $finish;
   end
endmodule
