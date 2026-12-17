entity pslbracket is
end entity;

architecture test of pslbracket is
    signal clk, a, b : bit;
    default clock is clk'event and clk = '1';
begin
    p1: assert always (a -> {true[- ] ; b});    -- Error
    p2: assert always (a -> {b ; true[> to 3]});  -- Error
end architecture;
