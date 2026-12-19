// Hierarchical references inside class methods and compilation-unit
// subroutines (IEEE 1800-2017 23.6): methods of classes declared in a
// module, in a parameterised class, or at compilation-unit scope read and
// write variables and nets of the design through a hierarchical name.

function automatic int unit_get_v();
   return vlog_class_hier2.s.v;
endfunction

class unit_cls;
   function int get_v();
      return vlog_class_hier2.s.v;
   endfunction
   static function int sget_v();
      return vlog_class_hier2.s.v;
   endfunction
   function void set_v(int x);
      vlog_class_hier2.s.v = x;
   endfunction
   function logic [7:0] get_w();
      return vlog_class_hier2.s.w;
   endfunction
endclass

class unit_param #(int W = 1);
   function int get_v();
      return vlog_class_hier2.s.v + W;
   endfunction
   function void set_v(int x);
      vlog_class_hier2.s.v = x;
   endfunction
endclass

module ch2_sub;
   int v = 5;
   logic [7:0] r = 8'h3c;
   wire [7:0] w = r + 8'd1;
   wire [31:0] vplus = v + 1;
   int seen;
   logic [7:0] rcomb;
   always @(v) seen = v;
   always_comb rcomb = r + 8'd2;
endmodule

module vlog_class_hier2;
   ch2_sub s();
   int cnt = 11;

   class mod_cls;
      int bias = 100;
      function int get_v();
         return s.v + bias;
      endfunction
      function void set_v(int x);
         vlog_class_hier2.s.v = x;
         s.r = 8'h70;
      endfunction
      function int get_cnt();
         return cnt;
      endfunction
      function void bump();
         vlog_class_hier2.cnt++;
      endfunction
   endclass

   class mod_param #(int W = 1);
      function int get_v();
         return vlog_class_hier2.s.v + W;
      endfunction
   endclass

   initial begin
      automatic unit_cls u = new;
      automatic unit_param#(10) up = new;
      automatic mod_cls m = new;
      automatic mod_param#(20) mp = new;
      automatic int err = 0;

      #1;
      if (unit_get_v() != 5) begin err++; $error("unit fn %0d", unit_get_v()); end
      if (u.get_v() != 5) begin err++; $error("unit get %0d", u.get_v()); end
      if (unit_cls::sget_v() != 5) begin err++; $error("unit sget %0d", unit_cls::sget_v()); end
      if (up.get_v() != 15) begin err++; $error("unit param %0d", up.get_v()); end
      if (m.get_v() != 105) begin err++; $error("mod get %0d", m.get_v()); end
      if (mp.get_v() != 25) begin err++; $error("mod param %0d", mp.get_v()); end
      if (u.get_w() !== 8'h3d) begin err++; $error("unit net %h", u.get_w()); end

      u.set_v(7);
      if (s.v != 7) begin err++; $error("unit set %0d", s.v); end
      up.set_v(9);
      if (s.v != 9 || u.get_v() != 9 || unit_get_v() != 9) begin
         err++; $error("unit param set %0d", s.v);
      end
      m.set_v(12);
      #1;
      if (s.v != 12 || u.get_v() != 12 || mp.get_v() != 32) begin
         err++; $error("mod set %0d", s.v);
      end
      if (u.get_w() !== 8'h71) begin err++; $error("net after write %h", u.get_w()); end
      if (s.seen != 12 || s.vplus != 13 || s.rcomb !== 8'h72) begin
         err++; $error("readers seen=%0d vplus=%0d rcomb=%h", s.seen, s.vplus, s.rcomb);
      end

      m.bump();
      if (cnt != 12 || m.get_cnt() != 12) begin
         err++; $error("cnt %0d %0d", cnt, m.get_cnt());
      end

      if (err == 0) $display("PASSED");
   end
endmodule
