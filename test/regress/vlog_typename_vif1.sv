// IEEE 1800-2017 20.6.1: $typename on virtual interfaces (plain, typedef,
// package-scoped typedef, modport, parameterized, arrays/containers, and
// parameterized class type parameters), plus %0p formatting of virtual
// interface handles (null and bound).

interface simple_if (input bit clk);
   logic [7:0] data;
   modport master_mp (input clk, output data);
   modport slave_mp  (input clk, input data);
endinterface

interface param_if #(int W = 4, type T = int);
   logic [W-1:0] bus;
   T payload;
   modport mp (input bus, output payload);
endinterface

package vif_pkg;
   typedef virtual simple_if simple_vif_t;
   typedef virtual simple_if.master_mp master_vif_t;
   typedef virtual fwd_if.mp fwd_mp_vif_t;
endpackage

interface fwd_if;
   logic sig;
   modport mp (input sig);
endinterface

class vif_holder #(type T = int);
   T val;

   function string type_name();
      return $typename(T);
   endfunction

   function string val_name();
      return $typename(val);
   endfunction

   function string dump_val();
      return $sformatf("(%s) %0p", $typename(val), val);
   endfunction
endclass

module vlog_typename_vif1;
   import vif_pkg::*;

   bit clk = 0;
   simple_if u_simple(clk);
   param_if #(8, byte) u_param();
   fwd_if u_fwd();

   virtual simple_if             v_plain;
   virtual interface simple_if   v_kw;
   simple_vif_t                  v_td;
   virtual simple_if.master_mp   v_mp;
   master_vif_t                  v_mp_td;
   fwd_mp_vif_t                  v_fwd_mp;

   virtual param_if              v_pdef;
   virtual param_if #(8, byte)   v_p8;
   virtual param_if #(8, byte).mp v_p8_mp;

   virtual simple_if             v_arr[2];
   virtual simple_if             v_q[$];
   virtual simple_if             v_da[];
   virtual simple_if             v_aa[string];

   vif_holder #(virtual simple_if)              h_plain;
   vif_holder #(simple_vif_t)                   h_td;
   vif_holder #(virtual simple_if.master_mp)    h_mp;
   vif_holder #(virtual param_if #(8, byte).mp) h_param;

   int errs = 0;

   function automatic void check(string what, string got, string exp);
      if (got != exp) begin
         $display("FAIL %s: got '%s', expected '%s'", what, got, exp);
         errs++;
      end
   endfunction

   initial begin
      string s;

      // Plain virtual interface: type, keyword form, typedef, scoped typedef, vars
      check("type plain",       $typename(virtual simple_if),           "virtual interface simple_if");
      check("type kw",          $typename(virtual interface simple_if), "virtual interface simple_if");
      check("type td",          $typename(simple_vif_t),                "virtual interface simple_if");
      check("type scoped td",   $typename(vif_pkg::simple_vif_t),       "virtual interface simple_if");
      check("var plain",        $typename(v_plain),                     "virtual interface simple_if");
      check("var kw",           $typename(v_kw),                        "virtual interface simple_if");
      check("var td",           $typename(v_td),                        "virtual interface simple_if");

      // Modport virtual interfaces (including forward-declared interface)
      check("type mp",          $typename(virtual simple_if.master_mp),           "virtual interface simple_if.master_mp");
      check("type mp kw",       $typename(virtual interface simple_if.slave_mp),  "virtual interface simple_if.slave_mp");
      check("type mp td",       $typename(master_vif_t),                          "virtual interface simple_if.master_mp");
      check("var mp",           $typename(v_mp),                                  "virtual interface simple_if.master_mp");
      check("var mp td",        $typename(v_mp_td),                               "virtual interface simple_if.master_mp");
      check("var fwd mp",       $typename(v_fwd_mp),                              "virtual interface fwd_if.mp");
      check("type fwd mp",      $typename(vif_pkg::fwd_mp_vif_t),                 "virtual interface fwd_if.mp");

      // Parameterized virtual interfaces
      check("param default",    $typename(virtual param_if),                             "virtual interface param_if#(4,int)");
      check("param explicit",   $typename(virtual param_if#(4, int)),                    "virtual interface param_if#(4,int)");
      check("param var def",    $typename(v_pdef),                                       "virtual interface param_if#(4,int)");
      check("param override",   $typename(virtual param_if#(8, byte)),                   "virtual interface param_if#(8,byte)");
      check("param named",      $typename(virtual param_if#(.T(logic [7:0]), .W(16))),   "virtual interface param_if#(16,logic[7:0])");
      check("param var 8",      $typename(v_p8),                                         "virtual interface param_if#(8,byte)");
      check("param mp type",    $typename(virtual param_if#(8, byte).mp),                "virtual interface param_if#(8,byte).mp");
      check("param mp var",     $typename(v_p8_mp),                                      "virtual interface param_if#(8,byte).mp");

      // Arrays and containers of virtual interfaces
      check("array",            $typename(v_arr),    "virtual interface simple_if$[0:1]");
      check("array elem",       $typename(v_arr[0]), "virtual interface simple_if");
      check("queue",            $typename(v_q),      "virtual interface simple_if$[$]");
      check("queue elem",       $typename(v_q[0]),   "virtual interface simple_if");
      check("dynarray",         $typename(v_da),     "virtual interface simple_if$[]");
      check("assoc",            $typename(v_aa),     "virtual interface simple_if$[string]");

      // Parameterized class holding virtual interface type parameter
      h_plain = new;
      h_td    = new;
      h_mp    = new;
      h_param = new;

      check("cls T plain",      h_plain.type_name(), "virtual interface simple_if");
      check("cls val plain",    h_plain.val_name(),  "virtual interface simple_if");
      check("cls T td",         h_td.type_name(),    "virtual interface simple_if");
      check("cls T mp",         h_mp.type_name(),    "virtual interface simple_if.master_mp");
      check("cls val mp",       h_mp.val_name(),     "virtual interface simple_if.master_mp");
      check("cls T param",      h_param.type_name(), "virtual interface param_if#(8,byte).mp");
      check("cls val param",    h_param.val_name(),  "virtual interface param_if#(8,byte).mp");

      check("cls type arg",     $typename(vif_holder#(virtual simple_if)),
            "class vif_holder#(virtual interface simple_if)");
      check("cls var plain",    $typename(h_plain),
            "class vif_holder#(virtual interface simple_if)");
      check("cls var td",       $typename(h_td),
            "class vif_holder#(virtual interface simple_if)");
      check("cls var mp",       $typename(h_mp),
            "class vif_holder#(virtual interface simple_if.master_mp)");
      check("cls var param",    $typename(h_param),
            "class vif_holder#(virtual interface param_if#(8,byte).mp)");

      // %0p formatting of null and bound virtual interface handles
      check("dump null",        h_plain.dump_val(), "(virtual interface simple_if) null");
      h_plain.val = u_simple;
      s = h_plain.dump_val();
      if (s.len() <= 30 || s.substr(0, 29) != "(virtual interface simple_if) "
          || s == "(virtual interface simple_if) null") begin
         $display("FAIL dump bound: got '%s'", s);
         errs++;
      end

      h_param.val = u_param;
      v_fwd_mp = u_fwd.mp;
      if (v_fwd_mp == null) begin
         $display("FAIL v_fwd_mp null");
         errs++;
      end

      if (errs == 0)
         $display("PASSED");
      else
         $fatal(1, "%0d errors", errs);
   end
endmodule
