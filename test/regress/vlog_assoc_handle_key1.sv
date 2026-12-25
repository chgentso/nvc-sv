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

    begin
      automatic chandle ck;
      automatic event ek;
      automatic vif_t vk;
      automatic int sum = 0;

      if (!ch_map.first(ck) || ch_map[ck] !== 11)
        $fatal(1, "chandle first failed");
      if (ch_map.next(ck))
        $fatal(1, "chandle unexpected next");

      if (ev_map.first(ek)) begin
        do sum += ev_map[ek];
        while (ev_map.next(ek));
      end
      if (sum !== 66)
        $fatal(1, "event traversal sum mismatch: %0d", sum);

      sum = 0;
      foreach (ev_map[ek_i])
        sum += ev_map[ek_i];
      if (sum !== 66)
        $fatal(1, "event foreach sum mismatch: %0d", sum);

      sum = 0;
      if (vif_map.first(vk)) begin
        do sum += vif_map[vk];
        while (vif_map.next(vk));
      end
      if (sum !== 96)
        $fatal(1, "vif traversal sum mismatch: %0d", sum);

      sum = 0;
      foreach (vif_map[vk_i])
        sum += vif_map[vk_i];
      if (sum !== 96)
        $fatal(1, "vif foreach sum mismatch: %0d", sum);
    end

    $display("PASSED");
  end
endmodule
