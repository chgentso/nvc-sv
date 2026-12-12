library ieee;
use ieee.std_logic_1164.all;

entity mixed_alias1 is
end entity;

architecture test of mixed_alias1 is
  component jmp_pe is
    port (A : inout std_logic; B : inout std_logic);
  end component;

  component jmp_al is
    port (A : inout std_logic; B : inout std_logic);
  end component;

  component wrap_cat is
    port (en  : in std_logic;
          d   : in std_logic_vector(1 downto 0);
          a   : inout std_logic;
          b   : inout std_logic;
          obs : out std_logic_vector(1 downto 0));
  end component;

  signal p1, p2 : std_logic := 'Z';
  signal a1, a2 : std_logic := 'Z';
  signal c1, c2 : std_logic := 'Z';
  signal en     : std_logic := '0';
  signal d      : std_logic_vector(1 downto 0) := "00";
  signal obs    : std_logic_vector(1 downto 0);
begin
  u_pe:  jmp_pe port map (A => p1, B => p2);
  u_al:  jmp_al port map (A => a1, B => a2);
  u_cat: wrap_cat port map (en => en, d => d, a => c1, b => c2, obs => obs);

  process
    procedure check_pair(tag : string; x, y, ex, ey : std_logic) is
    begin
      assert x = ex and y = ey
        report tag & ": got " & std_logic'image(x) & "," & std_logic'image(y)
               & " expected " & std_logic'image(ex) & "," & std_logic'image(ey)
        severity failure;
    end procedure;
  begin
    p1 <= 'Z'; p2 <= 'Z';
    a1 <= 'Z'; a2 <= 'Z';
    c1 <= 'Z'; c2 <= 'Z';
    wait for 1 ns;
    check_pair("pe_init", p1, p2, 'Z', 'Z');
    check_pair("al_init", a1, a2, 'Z', 'Z');
    check_pair("cat_init", c1, c2, 'Z', 'Z');
    assert obs = "ZZ" report "cat_init obs=" & to_string(obs) severity failure;

    -- Drive one side of port-expr and alias jumpers
    p1 <= '1';
    a1 <= '1';
    wait for 1 ns;
    check_pair("pe_1", p1, p2, '1', '1');
    check_pair("al_1", a1, a2, '1', '1');

    -- Contention on both sides -> X
    p2 <= '0';
    a2 <= '0';
    wait for 1 ns;
    check_pair("pe_X", p1, p2, 'X', 'X');
    check_pair("al_X", a1, a2, 'X', 'X');

    -- Release first side -> second side wins
    p1 <= 'Z';
    a1 <= 'Z';
    wait for 1 ns;
    check_pair("pe_0", p1, p2, '0', '0');
    check_pair("al_0", a1, a2, '0', '0');

    -- Plain inout concat connection from VHDL
    c1 <= '1';
    c2 <= '0';
    wait for 1 ns;
    assert obs = "10" report "cat_vhdl obs=" & to_string(obs) severity failure;

    en <= '1';
    d  <= "01";
    wait for 1 ns;
    check_pair("cat_X", c1, c2, 'X', 'X');
    assert is_x(obs) report "cat_X obs=" & to_string(obs) severity failure;

    c1 <= 'Z';
    c2 <= 'Z';
    wait for 1 ns;
    check_pair("cat_sv", c1, c2, '0', '1');
    assert obs = "01" report "cat_sv obs=" & to_string(obs) severity failure;

    en <= '0';
    wait for 1 ns;
    check_pair("cat_Z", c1, c2, 'Z', 'Z');
    assert obs = "ZZ" report "cat_Z obs=" & to_string(obs) severity failure;

    report "PASSED";
    wait;
  end process;
end architecture;
