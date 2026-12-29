-- Regression test for IEEE 1076 LRM delta-cycle exactness, hold-time-safe
-- clocked demotion, sensitivity-exact demote wakeup, and direct svcore<->svcore
-- VHDL inter-region arena bridges (including 'U'->'X', demote/re-promote,
-- 2-state mode, and multi-threaded execution).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 1. Two-phase FF (t+1d) and FF->comb->out (t+2d) delta ordering DUT
entity lrm_d1_ff_comb is
  port (
    clk    : in  std_logic;
    rst    : in  std_logic;
    d      : in  std_logic_vector(7 downto 0);
    q_ff   : out std_logic_vector(7 downto 0);
    q_comb : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of lrm_d1_ff_comb is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q_ff <= (others => '0');
      else
        q_ff <= d;
      end if;
    end if;
  end process;

  -- q_ff updates at t+1d; q_comb reads q_ff and updates at t+2d.
  q_comb <= not q_ff;
end architecture;

-- 2. Clocked demote hold-time safety (input changes on the same clock edge as
--    a NUMERIC_STD metavalue warning inside a clocked process)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_d1_hold_demote is
  port (
    clk    : in  std_logic;
    din    : in  std_logic_vector(7 downto 0);
    bad_in : in  std_logic_vector(7 downto 0);
    use_bad : in std_logic;
    q_din  : out std_logic_vector(7 downto 0);
    q_bad  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of lrm_d1_hold_demote is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      q_din <= din;
      if use_bad = '1' then
        q_bad <= std_logic_vector(unsigned(bad_in) + 1);
      else
        q_bad <= bad_in;
      end if;
    end if;
  end process;
end architecture;

-- 3. Sibling process wakeup exactness (unrelated sibling in same region must
--    NOT spuriously re-run or emit duplicate warnings/reports when another
--    process triggers a NUMERIC_STD demotion)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_d1_sibling is
  port (
    clk     : in  std_logic;
    sib_in  : in  std_logic_vector(3 downto 0);
    trig_in : in  std_logic_vector(3 downto 0);
    sib_out : out std_logic_vector(3 downto 0);
    trg_out : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of lrm_d1_sibling is
  signal cnt : unsigned(7 downto 0) := (others => '0');
begin
  -- Pure dummy FF so region promotes cleanly
  process (clk)
  begin
    if rising_edge(clk) then
      cnt <= cnt + 1;
    end if;
  end process;

  p_sib : process (sib_in)
  begin
    report "SIB_EVAL" severity note;
    sib_out <= std_logic_vector(unsigned(sib_in) + 1);
  end process;

  p_trig : process (trig_in)
  begin
    trg_out <= std_logic_vector(unsigned(trig_in) + 1);
  end process;
end architecture;

-- 4. Multi-region VHDL bridge source (forces separate region via inout dummy)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_d1_br_src is
  port (
    clk     : in  std_logic;
    in_bit  : in  std_logic;
    in_vec  : in  std_logic_vector(7 downto 0);
    b_bit   : out std_logic;
    b_vec   : out std_logic_vector(7 downto 0);
    b_clk   : out std_logic
  );
end entity;

architecture rtl of lrm_d1_br_src is
  signal r_bit : std_logic := '0';
  signal r_vec : std_logic_vector(7 downto 0) := (others => '0');
  signal r_clk : std_logic := '0';
begin
  process (clk)
  begin
    if rising_edge(clk) then
      r_clk <= not r_clk;
      r_bit <= in_bit;
      r_vec <= in_vec;
    end if;
  end process;

  b_bit <= r_bit;
  b_vec <= r_vec;
  b_clk <= r_clk;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_d1_br_dst is
  port (
    clk   : in  std_logic;
    b_bit : in  std_logic;
    b_vec : in  std_logic_vector(7 downto 0);
    b_clk : in  std_logic;
    o_bit : out std_logic;
    o_vec : out std_logic_vector(7 downto 0);
    o_div : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of lrm_d1_br_dst is
  signal div_cnt : unsigned(7 downto 0) := (others => '0');
begin
  process (clk)
  begin
    if rising_edge(clk) then
      o_bit <= b_bit;
      o_vec <= b_vec;
    end if;
  end process;

  process (b_clk)
  begin
    if rising_edge(b_clk) then
      div_cnt <= div_cnt + 1;
    end if;
  end process;

  o_div <= std_logic_vector(div_cnt);
end architecture;

-- Top-level testbench
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_lrm_delta1 is
end entity;

architecture tb of vhdl_svcore_lrm_delta1 is
  signal clk     : std_logic := '0';
  signal rst     : std_logic := '1';
  signal done    : boolean := false;

  -- Test 1
  signal d1      : std_logic_vector(7 downto 0) := x"00";
  signal q1_ff   : std_logic_vector(7 downto 0);
  signal q1_comb : std_logic_vector(7 downto 0);
  signal seq_idx : integer := 0;

  -- Test 2
  signal din2    : std_logic_vector(7 downto 0) := x"11";
  signal bad2    : std_logic_vector(7 downto 0) := x"20";
  signal use_b2  : std_logic := '0';
  signal q2_din  : std_logic_vector(7 downto 0);
  signal q2_bad  : std_logic_vector(7 downto 0);

  -- Test 3: start trg3_in at "UUUU" (wait until clean "0001" promotes, then
  -- pulse "0001" -> "UUUU" -> "0001" -> "UUUU" to test P0-1a/P0-1b!)
  signal sib3_in : std_logic_vector(3 downto 0) := "0001";
  signal trg3_in : std_logic_vector(3 downto 0) := "0001";
  signal sib3_o  : std_logic_vector(3 downto 0);
  signal trg3_o  : std_logic_vector(3 downto 0);

  -- Test 4 (direct inter-region VHDL bridges: br_bit/br_vec/br_clk have NO
  -- external observers so Drop 2B bridges them directly between arenas!)
  signal br_ibit : std_logic := '0';
  signal br_ivec : std_logic_vector(7 downto 0) := x"10";
  signal br_bit  : std_logic;
  signal br_vec  : std_logic_vector(7 downto 0);
  signal br_clk  : std_logic;
  signal o4_bit  : std_logic;
  signal o4_vec  : std_logic_vector(7 downto 0);
  signal o4_div  : std_logic_vector(7 downto 0);
begin
  clk <= not clk after 5 ns when not done else '0';

  u_ff_comb : entity work.lrm_d1_ff_comb
    port map (clk => clk, rst => rst, d => d1, q_ff => q1_ff, q_comb => q1_comb);

  u_hold : entity work.lrm_d1_hold_demote
    port map (clk => clk, din => din2, bad_in => bad2, use_bad => use_b2,
              q_din => q2_din, q_bad => q2_bad);

  u_sib : entity work.lrm_d1_sibling
    port map (clk => clk, sib_in => sib3_in, trig_in => trg3_in,
              sib_out => sib3_o, trg_out => trg3_o);

  u_br_src : entity work.lrm_d1_br_src
    port map (clk => clk, in_bit => br_ibit, in_vec => br_ivec,
              b_bit => br_bit, b_vec => br_vec, b_clk => br_clk);

  u_br_dst : entity work.lrm_d1_br_dst
    port map (clk => clk, b_bit => br_bit, b_vec => br_vec, b_clk => br_clk,
              o_bit => o4_bit, o_vec => o4_vec, o_div => o4_div);

  -- Delta-ordering monitor for Test 1 (must match --vhdl-engine=off exactly)
  p_mon_ff : process (q1_ff)
  begin
    if now > 0 ns then
      report "T1_FF q=" & to_hstring(q1_ff) severity note;
    end if;
  end process;

  p_mon_comb : process (q1_comb)
  begin
    if now > 0 ns then
      report "T1_COMB q=" & to_hstring(q1_comb) severity note;
    end if;
  end process;

  -- Observe destination outputs (NOT br_bit/br_vec) so direct bridges stay live
  p_mon_br : process (o4_bit, o4_vec)
  begin
    if now > 0 ns then
      report "T4_OUT bit=" & std_logic'image(o4_bit)
             & " vec=" & to_string(o4_vec) severity note;
    end if;
  end process;

  -- Simultaneous clock-edge din2 transition for Test 2 (single driver to avoid
  -- resolution conflict: x"42" before seq_idx=20 edge, x"99" ON seq_idx=20 edge)
  p_hold_edge : process (clk)
  begin
    if rising_edge(clk) then
      if seq_idx < 20 then
        din2 <= x"42";
      else
        din2 <= x"99";
      end if;
    end if;
  end process;

  p_stim : process
  begin
    -- Let regions promote during clean cycles
    rst <= '1';
    for i in 0 to 11 loop
      wait until rising_edge(clk);
      seq_idx <= seq_idx + 1;
    end loop;
    rst <= '0';

    -- Test 1: drive d1 and verify exact t+1d q_ff and t+2d q_comb ordering
    d1 <= x"A5";
    wait until rising_edge(clk);
    seq_idx <= seq_idx + 1;
    wait for 1 ns;
    assert q1_ff = x"A5" report "T1 bad q1_ff" severity failure;
    assert q1_comb = x"5A" report "T1 bad q1_comb" severity failure;

    d1 <= x"3C";
    wait until rising_edge(clk);
    seq_idx <= seq_idx + 1;
    wait for 1 ns;

    -- Advance to seq_idx = 20 for Test 2 clocked demote + simultaneous din2 change
    while seq_idx < 19 loop
      wait until rising_edge(clk);
      seq_idx <= seq_idx + 1;
    end loop;
    use_b2 <= '1';
    bad2   <= "UUUU0000";
    wait until rising_edge(clk);
    seq_idx <= seq_idx + 1;
    wait for 1 ns;
    -- Pre-edge din2 was x"42" (NOT post-edge x"99"!)
    report "T2_HOLD q_din=" & to_hstring(q2_din)
           & " q_bad=" & to_string(q2_bad) severity note;
    assert q2_din = x"42"
      report "T2 hold-time shoot-through: expected 42 got " & to_hstring(q2_din)
      severity failure;
    use_b2 <= '0';
    bad2   <= x"05";

    -- Test 3 (P0-1a & P0-1b):
    -- First pulse sib3_in during promoted cycles ("0001" -> "0011") and
    -- wait clean cycles; later when p_trig demotes, p_sib must NOT
    -- spuriously re-fire!  Then test UUUU -> 0001 -> UUUU across promoted
    -- cycles so Mode B must still wake on the current-delta change.
    wait for 2 ns;
    sib3_in <= "0011";
    wait until rising_edge(clk);
    wait for 2 ns;
    trg3_in <= "UUUU";
    wait for 2 ns;
    report "T3_TRIG1 trg_out=" & to_string(trg3_o) severity note;
    trg3_in <= "0010";
    for i in 0 to 12 loop
      wait until rising_edge(clk);
    end loop;
    wait for 2 ns;
    trg3_in <= "UUUU";
    wait for 2 ns;
    report "T3_TRIG2 trg_out=" & to_string(trg3_o) severity note;
    trg3_in <= "0010";
    wait for 2 ns;

    -- Test 4: clean -> 'U' -> 'X' -> 'Z' -> clean across direct VHDL bridges
    br_ibit <= '0';
    br_ivec <= x"21";
    for i in 0 to 10 loop
      wait until rising_edge(clk);
    end loop;
    report "T4_C0 o_bit=" & std_logic'image(o4_bit)
           & " o_vec=" & to_string(o4_vec)
           & " o_div=" & to_hstring(o4_div) severity note;

    -- 'U' then 'X' transition across direct VHDL bridge
    br_ibit <= 'U';
    br_ivec <= (others => 'U');
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    report "T4_U o_bit=" & std_logic'image(o4_bit)
           & " o_vec=" & to_string(o4_vec) severity note;

    br_ibit <= 'X';
    br_ivec <= (others => 'X');
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    report "T4_X o_bit=" & std_logic'image(o4_bit)
           & " o_vec=" & to_string(o4_vec) severity note;

    -- 'Z' forces transient demote, then clean cycles allow re-promote
    br_ibit <= 'Z';
    br_ivec <= "ZZZZ0101";
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    report "T4_Z o_bit=" & std_logic'image(o4_bit)
           & " o_vec=" & to_string(o4_vec) severity note;

    br_ibit <= '1';
    br_ivec <= x"43";
    for i in 0 to 15 loop
      wait until rising_edge(clk);
    end loop;
    report "T4_C1 o_bit=" & std_logic'image(o4_bit)
           & " o_vec=" & to_string(o4_vec)
           & " o_div=" & to_hstring(o4_div) severity note;

    report "PASS vhdl_svcore_lrm_delta1" severity note;
    done <= true;
    wait;
  end process;
end architecture;
