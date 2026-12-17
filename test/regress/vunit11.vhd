-- A verification unit bound to an architecture with a configuration
-- specification in its declarative part

entity vunit11_sub is
end entity;

architecture a of vunit11_sub is
begin
end architecture;

-------------------------------------------------------------------------------

entity vunit11 is
end entity;

architecture test of vunit11 is
    component vunit11_sub is
    end component;

    for u : vunit11_sub use entity work.vunit11_sub(a);

    signal clk : bit := '0';
    signal s : natural := 0;
begin
    u : component vunit11_sub;

    clk <= not clk after 5 ns when now < 50 ns;
    s <= s + 1 when rising_edge(clk);
end architecture;

-------------------------------------------------------------------------------

vunit vu (vunit11(test)) {
    default clock is rising_edge(clk);
    a1: assert always s < 10 report "s too large";
    c1: cover {s = 3} report "s reached 3";
}
