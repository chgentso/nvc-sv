module vlog2 (input tck, input w_in, output w_out, output w_out2);
  reg soc_tck;
  reg [3:0] bus;

  always @(*) begin
    soc_tck = tck;
    bus = {4{tck}};
  end

  missing_core u_core (
    .io_jtag_tck(soc_tck),
    .io_sel(bus[1:0]),
    .io_cat({w_in, 1'b0}),
    .io_out(w_out)
  );

  missing_pair u_p1 (.d(w_in), .q(w_out)),
               u_p2 (.d(soc_tck), .q(w_out2));
endmodule
