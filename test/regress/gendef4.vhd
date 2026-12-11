library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity leaf4 is
    generic ( V : real := 0.0;
              W : natural := 4 );
    port ( i : in real := V;
           o, q : out real;
           n : out natural );
end entity;

architecture test of leaf4 is
    constant k : real := V * 2.0;
    subtype row_t is unsigned(W - 1 downto 0);

    function f (row : row_t) return natural is
    begin
        return row'length;
    end function;

    signal s : unsigned(15 downto 0) := (others => '1');
begin
    o <= i;
    q <= k;
    n <= f(s(W + 2 downto 3));
end architecture;

-------------------------------------------------------------------------------

entity gendef4 is
    generic ( Value_g : string := "1.33";
              Width_g : string := "6" );
end entity;

architecture test of gendef4 is
    signal ip : real := 7.0;
    signal o1, q1, o2, q2, o3, q3, o4, q4, o5, q5, o6, q6 : real;
    signal n1, n2, n3, n4, n5, n6 : natural;
    constant v_c : real := real'value(Value_g);
    constant w_c : natural := natural'value(Width_g);
begin

    -- Omitted first, then a non-literal actual, then omitted again
    u1: entity work.leaf4
        port map ( i => ip, o => o1, q => q1, n => n1 );

    u2: entity work.leaf4
        generic map ( V => real'value(Value_g), W => natural'value(Width_g) )
        port map ( o => o2, q => q2, n => n2 );

    u3: entity work.leaf4
        port map ( o => o3, q => q3, n => n3 );

    -- Literal actual, and one equal to the default
    u4: entity work.leaf4
        generic map ( V => 2.5, W => 5 )
        port map ( o => o4, q => q4, n => n4 );

    u5: entity work.leaf4
        generic map ( V => 0.0, W => 4 )
        port map ( o => o5, q => q5, n => n5 );

    u6: entity work.leaf4
        generic map ( V => v_c, W => w_c )
        port map ( o => o6, q => q6, n => n6 );

    check: process is
    begin
        wait for 1 ns;
        assert o1 = 7.0 and q1 = 0.0 and n1 = 4 report "u1";
        assert o2 = 1.33 and q2 = 2.66 and n2 = 6 report "u2";
        assert o3 = 0.0 and q3 = 0.0 and n3 = 4 report "u3";
        assert o4 = 2.5 and q4 = 5.0 and n4 = 5 report "u4";
        assert o5 = 0.0 and q5 = 0.0 and n5 = 4 report "u5";
        assert o6 = 1.33 and q6 = 2.66 and n6 = 6 report "u6";
        wait;
    end process;

end architecture;
