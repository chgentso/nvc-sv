module svsscanf_width1;
  int n, a, b;
  real r;
  byte ch;
  string s1, s2;

  initial begin
    // Underscores are excluded from real conversions (Table 21-7)
    n = $sscanf("2_34.5", "%f%c", r, ch);
    if (n !== 2 || r != 2.0 || ch !== 8'h5f) $fatal(1, "FAIL real _");

    n = $sscanf("3.5_e2", "%e%c", r, ch);
    if (n !== 2 || r != 3.5 || ch !== 8'h5f) $fatal(1, "FAIL exp _");

    r = 7.0;
    n = $sscanf("_", "%f", r);
    if (n !== 0 || r != 7.0) $fatal(1, "FAIL bare _");

    // Maximum field widths (21.3.4.3)
    n = $sscanf("98765", "%2d%3d", a, b);
    if (n !== 2 || a !== 98 || b !== 765) $fatal(1, "FAIL int width");

    n = $sscanf("  45  678", "%2d%3d", a, b);
    if (n !== 2 || a !== 45 || b !== 678) $fatal(1, "FAIL ws width");

    n = $sscanf("ABCDEFGH", "%3s%5s", s1, s2);
    if (n !== 2 || s1 != "ABC" || s2 != "DEFGH") $fatal(1, "FAIL str width");

    n = $sscanf("2.71828", "%4f%c", r, ch);
    if (n !== 2 || r != 2.71 || ch !== "8") $fatal(1, "FAIL real width");

    n = $sscanf("12345", "%0d", a);
    if (n !== 1 || a !== 12345) $fatal(1, "FAIL zero width");

    // Assignment suppression with width
    n = $sscanf("12345", "%*2d%d", a);
    if (n !== 1 || a !== 345) $fatal(1, "FAIL suppress");

    // Oversized width does not truncate or overflow
    n = $sscanf("ab12", "%99999999999999999999h", a);
    if (n !== 1 || a !== 32'hab12) $fatal(1, "FAIL wide width");

    $display("PASSED");
  end
endmodule
