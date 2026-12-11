-- A force of mode in through an external name in an instance that a
-- configuration binds is found after the port it targets was lowered

entity vhdl_force_in3_leaf is
    port ( i : in bit;
           o : out bit );
end entity;

architecture test of vhdl_force_in3_leaf is
begin
    o <= i;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in3_forcer is
end entity;

architecture test of vhdl_force_in3_forcer is
begin
    process is
    begin
        wait for 1 ns;
        << signal .vhdl_force_in3_top.u.i : bit >> <= force in '1';
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in3_top is
end entity;

architecture test of vhdl_force_in3_top is
    component forcer is
    end component;

    signal a, b : bit := '0';
begin
    u: entity work.vhdl_force_in3_leaf port map ( i => a, o => b );
    f: component forcer;

    check: process is
    begin
        wait for 2 ns;
        report "a=" & bit'image(a) & " b=" & bit'image(b);
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

configuration vhdl_force_in3 of vhdl_force_in3_top is
    for test
        for f : forcer
            use entity work.vhdl_force_in3_forcer;
        end for;
    end for;
end configuration;
