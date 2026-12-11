-- A force of mode in through an external name in an instance inside an
-- if generate statement, elaborated after the port it targets

entity vhdl_force_in4_leaf is
    port ( i : in bit;
           o : out bit );
end entity;

architecture test of vhdl_force_in4_leaf is
begin
    o <= i;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in4_forcer is
end entity;

architecture test of vhdl_force_in4_forcer is
begin
    process is
    begin
        wait for 1 ns;
        << signal .vhdl_force_in4.u.i : bit >> <= force in '1';
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity vhdl_force_in4 is
    generic ( enable : boolean := true );
end entity;

architecture test of vhdl_force_in4 is
    signal a, b : bit := '0';
begin
    u: entity work.vhdl_force_in4_leaf port map ( i => a, o => b );

    g: if enable generate
        f: entity work.vhdl_force_in4_forcer;
    end generate;
end architecture;
