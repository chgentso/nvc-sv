// Wildcard associative array with string, integral, enum, and parameter keys
module vlog_assoc_wildcard1;
  localparam K_STR = "AB";
  localparam bit [15:0] K_INT = 16'h4344; // "CD"
  typedef enum bit [15:0] { K_ENUM = 16'h4546 } k_e; // "EF"

  initial begin
    automatic string m[*] = '{default: "miss", "XY": "xy", 16'h4142: "ab",
                              K_INT: "cd", K_ENUM: "ef"};
    if (m["AB"] != "ab") $fatal(1, "AB=%s", m["AB"]);
    if (m[K_STR] != "ab") $fatal(1, "K_STR=%s", m[K_STR]);
    if (m["CD"] != "cd") $fatal(1, "CD=%s", m["CD"]);
    if (m["EF"] != "ef") $fatal(1, "EF=%s", m["EF"]);
    if (m["XY"] != "xy") $fatal(1, "XY=%s", m["XY"]);
    if (m["ZZ"] != "miss") $fatal(1, "ZZ=%s", m["ZZ"]);
    m = '{"ok": "yes"};
    if (m.size() != 1 || m["ok"] != "yes") $fatal(1, "reassign");
    $display("PASSED");
  end
endmodule
