// Copyright (C) 2026  Christos Gentsos
//
// SPDX-License-Identifier: GPL-3.0-or-later

class many_base;
  rand bit [7:0] p0,  p1,  p2,  p3,  p4,  p5,  p6,  p7;
  rand bit [7:0] p8,  p9,  p10, p11, p12, p13, p14, p15;
  rand bit [7:0] p16, p17, p18, p19, p20, p21, p22, p23;
  rand bit [7:0] p24, p25, p26, p27, p28, p29, p30, p31;
  rand bit [7:0] p32, p33, p34, p35, p36, p37, p38, p39;
endclass

class sub_box;
  rand bit [7:0] v;
  constraint c_v { v == 8'h5a; }
endclass

class many_rand extends many_base;
  rand bit [7:0] p40, p41, p42, p43, p44, p45, p46, p47;
  rand bit [7:0] p48, p49, p50, p51, p52, p53, p54, p55;
  rand bit [7:0] p56, p57, p58, p59, p60, p61, p62, p63;
  rand bit [7:0] p64, p65, p66, p67, p68, p69, p70, p71;
  rand bit [7:0] p72, p73, p74, p75, p76, p77, p78, p79;
  rand bit [7:0] p80, p81, p82, p83, p84, p85, p86, p87;
  rand bit [7:0] p88, p89, p90, p91, p92, p93, p94, p95;
  rand bit [7:0] p96, p97, p98, p99, p100, p101, p102, p103;
  rand bit [7:0] p104, p105, p106, p107, p108, p109, p110, p111;
  rand bit [7:0] p112, p113, p114, p115, p116, p117, p118, p119;
  rand bit [7:0] p120, p121, p122, p123, p124, p125, p126, p127;
  rand bit [7:0] p128, p129, p130, p131, p132, p133;
  rand sub_box sub;

  constraint c_fix {
    p0   == 8'h11;
    p63  == 8'h22;
    p65  == 8'h44;
    p127 == 8'h55;
  }

  function new();
    sub = new();
  endfunction
endclass

module crv_randmode_many1;
  initial begin
    static many_rand m = new();

    if (m.rand_mode() !== 1 || m.p64.rand_mode() !== 1 ||
        m.p128.rand_mode() !== 1 || m.p133.rand_mode() !== 1)
      $fatal(1, "initial rand_mode mismatch");

    // Turn off properties in words 0, 1, and 2 (indices 63, 64, 128, 133)
    m.p0 = 8'ha0;
    m.p63 = 8'ha1;
    m.p64 = 8'ha2;
    m.p65 = 8'ha3;
    m.p127 = 8'ha4;
    m.p128 = 8'ha5;
    m.p133 = 8'ha6;

    m.p64.rand_mode(0);
    if (m.p64.rand_mode() !== 0 || m.p0.rand_mode() !== 1 ||
        m.p63.rand_mode() !== 1 || m.p65.rand_mode() !== 1 ||
        m.rand_mode() !== 0)
      $fatal(1, "word 1 single-bit rand_mode mismatch");

    m.p128.rand_mode(0);
    m.p133.rand_mode(0);
    m.sub.rand_mode(0);
    if (m.p128.rand_mode() !== 0 || m.p133.rand_mode() !== 0 ||
        m.sub.rand_mode() !== 0 || m.p127.rand_mode() !== 1)
      $fatal(1, "word 2 single-bit rand_mode mismatch");

    m.sub.v = 8'hcc;
    if (!m.randomize() with { p64 == 8'ha2; p128 == 8'ha5; p133 == 8'ha6; })
      $fatal(1, "randomize with disabled props failed");
    if (m.p0 !== 8'h11 || m.p63 !== 8'h22 || m.p65 !== 8'h44 ||
        m.p127 !== 8'h55)
      $fatal(1, "enabled props did not randomize: %h %h %h %h",
             m.p0, m.p63, m.p65, m.p127);
    if (m.p64 !== 8'ha2 || m.p128 !== 8'ha5 || m.p133 !== 8'ha6)
      $fatal(1, "disabled props changed: %h %h %h", m.p64, m.p128, m.p133);
    if (m.sub.v !== 8'hcc)
      $fatal(1, "disabled nested handle changed: %h", m.sub.v);

    // Re-enable word 1 and word 2 properties
    m.p64.rand_mode(1);
    m.p128.rand_mode(1);
    m.p133.rand_mode(1);
    m.sub.rand_mode(1);
    if (m.rand_mode() !== 1 || m.p64.rand_mode() !== 1 ||
        m.p128.rand_mode() !== 1 || m.p133.rand_mode() !== 1)
      $fatal(1, "re-enable rand_mode mismatch");

    if (!m.randomize() with { p64 == 8'h33; p128 == 8'h66; p133 == 8'h77; })
      $fatal(1, "randomize after re-enable failed");
    if (m.p64 !== 8'h33 || m.p128 !== 8'h66 || m.p133 !== 8'h77 ||
        m.sub.v !== 8'h5a)
      $fatal(1, "re-enabled props did not randomize: %h %h %h %h",
             m.p64, m.p128, m.p133, m.sub.v);

    // Whole-object rand_mode(0) disables all words
    m.rand_mode(0);
    if (m.rand_mode() !== 0 || m.p0.rand_mode() !== 0 ||
        m.p64.rand_mode() !== 0 || m.p128.rand_mode() !== 0 ||
        m.p133.rand_mode() !== 0 || m.sub.rand_mode() !== 0)
      $fatal(1, "whole-object rand_mode(0) mismatch");

    // Re-enable only p128; whole-object rand_mode() must stay 0
    m.p128.rand_mode(1);
    if (m.rand_mode() !== 0 || m.p128.rand_mode() !== 1 ||
        m.p64.rand_mode() !== 0)
      $fatal(1, "partial re-enable mismatch");

    // Whole-object rand_mode(1) enables all words
    m.rand_mode(1);
    if (m.rand_mode() !== 1 || m.p0.rand_mode() !== 1 ||
        m.p64.rand_mode() !== 1 || m.p128.rand_mode() !== 1 ||
        m.p133.rand_mode() !== 1 || m.sub.rand_mode() !== 1)
      $fatal(1, "whole-object rand_mode(1) mismatch");

    // When disabled with an incompatible value, randomize() keeps it
    m.p64 = 8'ha2;
    m.p64.rand_mode(0);
    m.p128 = 8'ha5;
    m.p128.rand_mode(0);
    m.p133 = 8'ha6;
    m.p133.rand_mode(0);
    if (!m.randomize())
      $fatal(1, "unconstrained randomize with disabled props failed");
    if (m.p64 !== 8'ha2 || m.p128 !== 8'ha5 || m.p133 !== 8'ha6)
      $fatal(1, "disabled props changed on unconstrained randomize: %h %h %h",
             m.p64, m.p128, m.p133);

    $display("PASSED");
  end
endmodule
