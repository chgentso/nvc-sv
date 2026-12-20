module vlog_mos_strength1;
  reg en, d;
  wire v, obs;
  wire rn, rp, rc;
  wire m0, m1, r0, r1;
  reg [23:0] str;

  // Strength-only change propagated through nmos
  bufif1 (weak0, weak1) (v, 1'b0, 1'b1);
  bufif1 (strong0, strong1) (v, 1'b0, en);
  nmos (obs, v, 1'b1);

  // Resistive MOS reduces strong to pull (Table 28-8)
  rnmos (rn, d, 1'b1);
  rpmos (rp, d, 1'b0);
  rcmos (rc, d, 1'b1, 1'b0);

  // notif with unknown enable drives ambiguous strength (StL/StH)
  notif0 (m0, d, en);
  notif1 (m1, d, en);
  nmos (r0, m0, 1'b1);
  nmos (r1, m1, 1'b1);
  assign (weak0, weak1) r0 = ~d;
  assign (weak0, weak1) r1 = ~d;

  initial begin
    en = 1'b0; d = 1'b0; #1;
    $sformat(str, "%v", obs); if (str !== "We0") $fatal(1, "FAIL obs0 %s", str);
    $sformat(str, "%v", rn);  if (str !== "Pu0") $fatal(1, "FAIL rn0 %s", str);
    $sformat(str, "%v", rp);  if (str !== "Pu0") $fatal(1, "FAIL rp0 %s", str);
    $sformat(str, "%v", rc);  if (str !== "Pu0") $fatal(1, "FAIL rc0 %s", str);

    en = 1'b1; d = 1'b1; #1;
    $sformat(str, "%v", obs); if (str !== "St0") $fatal(1, "FAIL obs1 %s", str);
    $sformat(str, "%v", rn);  if (str !== "Pu1") $fatal(1, "FAIL rn1 %s", str);
    $sformat(str, "%v", rp);  if (str !== "Pu1") $fatal(1, "FAIL rp1 %s", str);
    $sformat(str, "%v", rc);  if (str !== "Pu1") $fatal(1, "FAIL rc1 %s", str);

    en = 1'b0; #1;
    $sformat(str, "%v", obs); if (str !== "We0") $fatal(1, "FAIL obs2 %s", str);

    // Ambiguous enable resolution: StL + We0 -> 0, StH + We1 -> 1
    d = 1'b1; en = 1'bx; #1;
    if (r0 !== 1'b0 || r1 !== 1'b0) $fatal(1, "FAIL ambig0 %b %b", r0, r1);
    d = 1'b0; #1;
    if (r0 !== 1'b1 || r1 !== 1'b1) $fatal(1, "FAIL ambig1 %b %b", r0, r1);
    en = 1'bz; #1;
    if (r0 !== 1'b1 || r1 !== 1'b1) $fatal(1, "FAIL ambigz1 %b %b", r0, r1);
    d = 1'b1; #1;
    if (r0 !== 1'b0 || r1 !== 1'b0) $fatal(1, "FAIL ambigz0 %b %b", r0, r1);

    $display("PASSED");
  end
endmodule
