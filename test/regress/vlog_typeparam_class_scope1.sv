// Test T::member_type deferred to elaboration when T is a module or interface
// type parameter bound to a class (including parameterized classes and
// overrides where the default class lacks the referenced typedef).
class cfg_c #(parameter type T = logic);
  typedef struct packed { T payload; } pkt_t;
endclass

class def_cls;
  typedef logic [7:0] a_t;
endclass

class ovr_cls;
  typedef logic [7:0]  a_t;
  typedef logic [63:0] b_t;
endclass

interface leaf_if #(parameter type P = logic);
  P v;
endinterface

interface mid_if #(parameter type X = cfg_c#(logic));
  leaf_if #(.P(X::pkt_t)) sub ();
endinterface

interface top_if #(parameter type X = cfg_c#(logic));
  mid_if #(.X(X)) sub ();
endinterface

module consumer #(parameter type C = def_cls) (output int width_out);
  typedef C::b_t wide_t;
  wide_t sig;

  initial begin
    sig = 64'h1234_5678_9abc_def0;
    width_out = $bits(sig);
  end
endmodule

module vlog_typeparam_class_scope1;
  mid_if #(.X(cfg_c#(logic [7:0])))  m8 ();
  mid_if #(.X(cfg_c#(logic [15:0]))) m16 ();
  mid_if                             mdef ();
  top_if #(.X(cfg_c#(logic [31:0]))) t32 ();

  int w;
  consumer #(.C(ovr_cls)) dut (.width_out(w));

  initial begin
    #1;
    if ($bits(m8.sub.v) !== 8 || $bits(m16.sub.v) !== 16
        || $bits(mdef.sub.v) !== 1 || $bits(t32.sub.sub.v) !== 32
        || w !== 64 || dut.sig !== 64'h1234_5678_9abc_def0) begin
      $display("FAILED: m8=%0d m16=%0d mdef=%0d t32=%0d w=%0d",
               $bits(m8.sub.v), $bits(m16.sub.v), $bits(mdef.sub.v),
               $bits(t32.sub.sub.v), w);
      $stop;
    end
    $display("PASSED");
  end
endmodule
