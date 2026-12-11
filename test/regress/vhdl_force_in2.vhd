-- A force of mode in through an external name from another instance, the
-- target found when the hierarchy is lowered before the forcing instance
-- is elaborated, or from an instance in an if generate statement that is
-- elaborated before the target

entity vhdl_force_in2_leaf is
    port ( i : in bit;
           o : out bit );
end entity;

architecture test of vhdl_force_in2_leaf is
begin
    o <= i;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in2_forcer is
end entity;

architecture test of vhdl_force_in2_forcer is
begin
    process is
    begin
        wait for 1 ns;
        << signal .vhdl_force_in2.u1.i : bit >> <= force in '1';
        << signal .vhdl_force_in2.c1.i : bit >> <= force '1';
        << signal .vhdl_force_in2.g(1).u.i : bit >> <= force in '1';
        wait for 1 ns;
        << signal .vhdl_force_in2.u1.i : bit >> <= release in;
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in2_forcer2 is
end entity;

architecture test of vhdl_force_in2_forcer2 is
begin
    process is
    begin
        wait for 1 ns;
        << signal .vhdl_force_in2.u4.i : bit >> <= force in '1';
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in2 is
    generic ( enable : boolean := true );
end entity;

architecture test of vhdl_force_in2 is
    component vhdl_force_in2_leaf is
        port ( i : in bit;
               o : out bit );
    end component;

    signal a, b, c, d, e, f, p, q : bit := '0';
    signal ga, gb : bit_vector(0 to 1) := "00";
begin
    g2: if enable generate
        f2: entity work.vhdl_force_in2_forcer2;
    end generate;

    u4: entity work.vhdl_force_in2_leaf port map ( i => p, o => q );
    u1: entity work.vhdl_force_in2_leaf port map ( i => a, o => b );
    u2: entity work.vhdl_force_in2_leaf port map ( i => c, o => d );   -- Not forced
    c1: component vhdl_force_in2_leaf port map ( i => e, o => f );

    g: for n in 0 to 1 generate
        u: entity work.vhdl_force_in2_leaf port map ( i => ga(n), o => gb(n) );
    end generate;

    f1: entity work.vhdl_force_in2_forcer;

    check: process is
    begin
        c <= '1';
        wait for 1500 ps;
        assert a = '0';
        assert b = '1';
        assert d = '1';
        assert e = '0';
        assert f = '1';
        assert ga = "00";
        assert gb = "01";
        assert p = '0';
        assert q = '1';
        wait for 1 ns;
        assert b = '0';
        assert f = '1';
        report "done";
        wait;
    end process;
end architecture;
