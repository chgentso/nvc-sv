-- A force of mode in through an external name changes the effective
-- value of a port of mode in but not the signal associated with it, also
-- when the port would otherwise share its signal with the actual (LRM 08
-- sections 10.5.2.1 and 14.7.3.3)

entity vhdl_force_in1_leaf is
    port ( i : in bit;
           o : out bit );
end entity;

architecture test of vhdl_force_in1_leaf is
begin
    o <= i;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in1_mid is
    port ( x : in bit;
           y : out bit );
end entity;

architecture test of vhdl_force_in1_mid is
begin
    v: entity work.vhdl_force_in1_leaf port map ( i => x, o => y );
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in1 is
end entity;

architecture test of vhdl_force_in1 is
    signal a, b, c, d : bit := '0';
    signal e, f, g, h : bit := '0';
begin
    u1: entity work.vhdl_force_in1_leaf port map ( i => a, o => b );
    u2: entity work.vhdl_force_in1_leaf port map ( i => c, o => d );
    m: entity work.vhdl_force_in1_mid port map ( x => e, y => f );
    u3: entity work.vhdl_force_in1_leaf port map ( i => g, o => h );

    check: process is
        alias u2_i is << signal .vhdl_force_in1.u2.i : bit >>;
        alias m_x is << signal .vhdl_force_in1.m.x : bit >>;
        alias m_v_i is << signal .vhdl_force_in1.m.v.i : bit >>;
    begin
        wait for 1 ns;

        -- Explicit mode in
        << signal .vhdl_force_in1.u1.i : bit >> <= force in '1';
        wait for 0 ns;
        assert << signal .vhdl_force_in1.u1.i : bit >> = '1';
        wait for 0 ns;
        assert b = '1';
        assert a = '0';
        << signal .vhdl_force_in1.u1.i : bit >> <= release in;
        wait for 0 ns;
        wait for 0 ns;
        assert b = '0';

        -- Default mode is in for a port of mode in, through an alias
        u2_i <= force '1';
        wait for 1 ns;
        assert u2_i = '1';
        assert d = '1';
        assert c = '0';

        -- The actual still changes the port when the force is released
        c <= '1';
        wait for 1 ns;
        assert d = '1';
        u2_i <= release;
        c <= '0';
        wait for 1 ns;
        assert u2_i = '0';
        assert d = '0';

        -- Two levels of ports of mode in
        m_v_i <= force in '1';
        wait for 1 ns;
        assert m_v_i = '1';
        assert m_x = '0';
        assert e = '0';
        assert f = '1';
        m_v_i <= release in;
        m_x <= force in '1';
        wait for 1 ns;
        assert m_x = '1';
        assert m_v_i = '1';
        assert e = '0';
        assert f = '1';
        m_x <= release in;
        wait for 1 ns;
        assert f = '0';

        -- Relative path name
        << signal u3.i : bit >> <= force in '1';
        wait for 1 ns;
        assert h = '1';
        assert g = '0';

        report "done";
        wait;
    end process;
end architecture;
