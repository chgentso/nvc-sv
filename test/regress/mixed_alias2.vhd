library ieee;
use ieee.std_logic_1164.all;

entity mixed_alias2 is
end entity;

architecture test of mixed_alias2 is
  component jmp_pe2 is
    port (A, B : inout std_logic);
  end component;
  component jmp3_drv is
    port (A, B, C : inout std_logic; oe, d : in std_logic);
  end component;
  component wrap_jmp is
    port (A, B, C : inout std_logic);
  end component;

  -- t15a + t15b: same VHDL signal on both ports, and ring of two jumpers
  signal r1, r2, r3 : std_logic := 'Z';
  -- t18: 3-port jumper with internal Verilog driver and C => open
  signal j1, j2 : std_logic := 'Z';
  signal oe, d : std_logic := '0';
  -- t14: 2-level hierarchy jumper
  signal h1, h2, h3 : std_logic := 'Z';
begin
  u0 : jmp_pe2 port map (A => r3, B => r3);
  u1 : jmp_pe2 port map (A => r1, B => r2);
  u2 : jmp_pe2 port map (A => r2, B => r1);
  u3 : jmp3_drv port map (A => j1, B => j2, C => open, oe => oe, d => d);
  u4 : wrap_jmp port map (A => h1, B => h2, C => h3);

  process
    procedure chk2(tag : string; a, b, ea, eb : std_logic) is
    begin
      assert a = ea and b = eb
        report tag & ": got " & std_logic'image(a) & " " & std_logic'image(b)
               & " exp " & std_logic'image(ea) & " " & std_logic'image(eb)
        severity failure;
    end procedure;

    procedure chk3(tag : string; a, b, c, ea, eb, ec : std_logic) is
    begin
      assert a = ea and b = eb and c = ec
        report tag & ": got " & std_logic'image(a) & " " & std_logic'image(b)
               & " " & std_logic'image(c)
        severity failure;
    end procedure;
  begin
    r1 <= 'Z'; r2 <= 'Z'; r3 <= 'Z';
    j1 <= 'Z'; j2 <= 'Z';
    h1 <= 'Z'; h2 <= 'Z';
    wait for 1 ns;
    chk3("ring_init", r1, r2, r3, 'Z', 'Z', 'Z');
    chk2("jmp3_init", j1, j2, 'Z', 'Z');
    chk2("hier_init", h1, h2, 'Z', 'Z');

    -- Ring + same-signal jumper
    r1 <= '1'; r3 <= '1';
    wait for 1 ns;
    chk3("ring_1", r1, r2, r3, '1', '1', '1');

    r1 <= 'Z'; r3 <= 'Z';
    wait for 1 ns;
    chk3("ring_rel", r1, r2, r3, 'Z', 'Z', 'Z');

    r2 <= '0'; r3 <= '0';
    wait for 1 ns;
    chk3("ring_0", r1, r2, r3, '0', '0', '0');

    -- 3-port jumper with internal driver and C => open
    oe <= '1'; d <= '1';
    wait for 1 ns;
    chk2("jmp3_v1", j1, j2, '1', '1');

    j1 <= '0';
    wait for 1 ns;
    chk2("jmp3_conflict", j1, j2, 'X', 'X');

    oe <= '0';
    wait for 1 ns;
    chk2("jmp3_j1_0", j1, j2, '0', '0');

    j1 <= 'H'; j2 <= 'L';
    wait for 1 ns;
    chk2("jmp3_weak", j1, j2, 'W', 'W');

    j1 <= 'Z'; j2 <= 'Z';
    wait for 1 ns;
    chk2("jmp3_end", j1, j2, 'Z', 'Z');

    -- 2-level hierarchy jumper
    h1 <= '1';
    wait for 1 ns;
    chk2("hier_1", h1, h2, '1', '1');

    h2 <= '0';
    wait for 1 ns;
    chk2("hier_X", h1, h2, 'X', 'X');

    h1 <= 'Z';
    wait for 1 ns;
    chk2("hier_0", h1, h2, '0', '0');

    h2 <= 'H'; h1 <= 'L';
    wait for 1 ns;
    chk2("hier_W", h1, h2, 'W', 'W');

    h1 <= 'Z'; h2 <= 'Z';
    wait for 1 ns;
    chk2("hier_Z", h1, h2, 'Z', 'Z');

    report "PASSED";
    wait;
  end process;
end architecture;
