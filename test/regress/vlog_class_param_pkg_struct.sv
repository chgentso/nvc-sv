package pf;
  typedef struct packed {
    int unsigned CcNumTl;
    int unsigned PqSize;
  } cfg_t;
endpackage

virtual class xxx #(parameter pf::cfg_t Cfg);
  typedef struct packed {
    logic [$clog2(Cfg.CcNumTl)-1:0] tl_index;
    logic [$clog2(Cfg.PqSize)-1:0] pq_index;
  } cmd_tag_t;
endclass

module vlog_class_param_pkg_struct;
  localparam pf::cfg_t Cfg0 = '{CcNumTl: 8, PqSize: 12};
  xxx#(Cfg0)::cmd_tag_t tag;

  initial begin
    if ($bits(tag) !== 7) $fatal(1, "bits %0d", $bits(tag));
    $display("PASSED");
  end
endmodule
