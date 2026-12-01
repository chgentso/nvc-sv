module vlog3 (input wire w);
  const logic c_en = 1'b1;

  missing_sv u_sv (.en(c_en), .cat({w, c_en}), .d(w));

  missing_sv2 u_sv1 (.p(w)),
              u_sv2 (.p(c_en));
endmodule
