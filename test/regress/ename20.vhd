-- An external name as the actual of a port of mode inout

entity ename20_sub is
    port ( d : inout bit );
end entity;

architecture a of ename20_sub is
begin
    process is
    begin
        wait for 1 ns;
        assert d = '1';
        d <= '0';
        wait for 1 ns;
        assert d = '0';
        report "done";
        wait;
    end process;
end architecture;

entity ename20 is
end entity;

architecture test of ename20 is
    signal s : bit := '1';
begin
    u : entity work.ename20_sub
        port map ( d => <<signal .ename20.s : bit>> );
end architecture;
