// Verify associative arrays keyed by chandle, event, and virtual interface
// handles (IEEE 1800-2017 7.8.4 / 7.8.5), including null keys.

interface bus_if;
  logic sig;
endinterface

module vlog_assoc_handle_key1;
  bus_if u0(), u1();
  typedef virtual bus_if vif_t;

  initial begin
    automatic chandle ch_null = null;
    int ch_map[chandle];
    event e1, e2;
    int ev_map[event];
    automatic vif_t v0 = u0, v1 = u1;
    int vif_map[vif_t];

    ch_map[ch_null] = 11;
    if (ch_map[null] !== 11)
      $fatal(1, "chandle map mismatch: %0d", ch_map[null]);

    ev_map[e1] = 21;
    ev_map[e2] = 22;
    ev_map[null] = 23;
    if (ev_map[e1] !== 21 || ev_map[e2] !== 22 || ev_map[null] !== 23)
      $fatal(1, "event map mismatch: %0d %0d %0d", ev_map[e1], ev_map[e2], ev_map[null]);

    vif_map[v0] = 31;
    vif_map[v1] = 32;
    vif_map[null] = 33;
    if (vif_map[v0] !== 31 || vif_map[v1] !== 32 || vif_map[null] !== 33)
      $fatal(1, "vif map mismatch: %0d %0d %0d", vif_map[v0], vif_map[v1], vif_map[null]);

    $display("PASSED");
  end
endmodule
