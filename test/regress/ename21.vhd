-- Relative external names in instance port maps resolve from the
-- enclosing architecture (IEEE 1076-2008 8.7)

entity ename21_sib is
end entity;

architecture a of ename21_sib is
    signal x : bit := '1';
begin
end architecture;

entity ename21_sub is
    port (
        d_rel : in bit;
        d_sib : in bit;
        d_abs : in bit;
        d_up  : in bit;
        d_inv : in bit
    );
end entity;

architecture a of ename21_sub is
    signal local_s : bit := '1';
begin
    process is
    begin
        wait for 1 ns;
        assert d_rel = '1';
        assert d_sib = '1';
        assert d_abs = '1';
        assert d_up  = '1';
        assert d_inv = '0';
        assert <<signal local_s : bit>> = '1';
        wait;
    end process;
end architecture;

entity ename21_mid is
end entity;

architecture a of ename21_mid is
    signal s : bit := '1';
begin
    sib: entity work.ename21_sib;
    u: entity work.ename21_sub
        port map (
            d_rel => <<signal s : bit>>,
            d_sib => <<signal sib.x : bit>>,
            d_abs => <<signal .ename21.top_s : bit>>,
            d_up  => <<signal ^.top_s : bit>>,
            d_inv => not <<signal s : bit>>
        );
end architecture;

entity ename21 is
end entity;

architecture test of ename21 is
    signal top_s : bit := '1';
begin
    mid: entity work.ename21_mid;
end architecture;
