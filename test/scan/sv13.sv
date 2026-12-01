interface iface_ports_only (ext_if_a.master a, ext_if_b.slave b);
endinterface

module mod_iface_only (ext_if_a.slave s);
endmodule

program prog_iface_only (ext_if_a.slave s);
endprogram

interface iface_no_ports;
endinterface

module mod_no_ports;
endmodule
