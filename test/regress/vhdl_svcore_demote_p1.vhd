-- Regression test covering all 3 live-reproduced P1 audit findings:
--   1. Pure-FF Mode-B island (n_comb_procs == 0, eval_handle == INVALID)
--      demoted on a rising clock edge when one input transitions clean -> 'X'
--      while another clean input changes simultaneously.
--   2. Multi-hop reverse-topo combinational chain (c3_c <- c2_c <- c1_c -> FF)
--      demoted on a rising clock edge, verifying settled pre-edge values and
--      that combinational reports are not fired prematurely during pre-edge
--      settling.
--   3. Partial sub-slice cutout PORT_OUT (bus_s(3 downto 0) from cutout +
--      bus_s(7 downto 4) from core + observer), verifying the parent region
--      is marked unpromotable and stays bit-exact with reference VHDL.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

--------------------------------------------------------------------------------
-- 1. Pure-FF Mode-B island (no combinational processes at all)
--------------------------------------------------------------------------------
entity vhdl_svcore_demote_p1_ff is
  port (
    clk_i   : in  std_ulogic;
    rstn_i  : in  std_ulogic;
    en_i    : in  std_ulogic;
    d_a_i   : in  std_ulogic_vector(7 downto 0);
    d_b_i   : in  std_ulogic_vector(7 downto 0);
    q_a_o   : out std_ulogic_vector(7 downto 0);
    q_b_o   : out std_ulogic_vector(7 downto 0);
    valid_o : out std_ulogic
  );
end entity;

architecture rtl of vhdl_svcore_demote_p1_ff is
begin
  seq_p: process(clk_i, rstn_i)
  begin
    if rstn_i = '0' then
      q_a_o   <= (others => '0');
      q_b_o   <= (others => '0');
      valid_o <= '0';
    elsif rising_edge(clk_i) then
      valid_o <= en_i;
      if en_i = '1' then
        q_a_o <= d_a_i;
        q_b_o <= d_b_i;
      end if;
    end if;
  end process;
end architecture;

--------------------------------------------------------------------------------
-- 2. Reverse-topo multi-hop comb chain + comb report guard
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_demote_p1_chain is
  port (
    clk_i   : in  std_ulogic;
    rstn_i  : in  std_ulogic;
    a_i     : in  std_ulogic_vector(7 downto 0);
    b_i     : in  std_ulogic_vector(7 downto 0);
    taint_i : in  std_ulogic_vector(7 downto 0);
    q_c2_o  : out std_ulogic_vector(7 downto 0);
    q_c3_o  : out std_ulogic_vector(7 downto 0);
    q_t_o   : out std_ulogic_vector(7 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_demote_p1_chain is
  signal c3_c   : std_ulogic_vector(7 downto 0);
  signal c2_c   : std_ulogic_vector(7 downto 0);
  signal c1_c   : std_ulogic_vector(7 downto 0);
  signal mask_r : std_ulogic_vector(7 downto 0) := x"3C";
begin
  -- Intentionally written in reverse topological order (c3 <- c2 <- c1)
  c3_c <= c2_c xor mask_r;
  c2_c <= (not c1_c) xor x"5A";
  c1_c <= a_i xor b_i;

  -- Comb report: must not fire spuriously during pre-edge settle.
  chk_p: process(c3_c, rstn_i)
  begin
    if rstn_i = '1' and is_x(c3_c) then
      report "CHAIN_RPT c3=" & to_hstring(c3_c);
    end if;
  end process;

  seq_p: process(clk_i, rstn_i)
  begin
    if rstn_i = '0' then
      mask_r <= x"3C";
      q_c2_o <= (others => '0');
      q_c3_o <= (others => '0');
      q_t_o  <= (others => '0');
    elsif rising_edge(clk_i) then
      mask_r <= mask_r(6 downto 0) & (not mask_r(7));
      q_c2_o <= c2_c;
      q_c3_o <= c3_c;
      q_t_o  <= taint_i;
    end if;
  end process;
end architecture;

--------------------------------------------------------------------------------
-- 3. Partial sub-slice cutout PORT_OUT + core slice driver + observer
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_demote_p1_cut is
  port (
    clk_i  : in  std_ulogic;
    rstn_i : in  std_ulogic;
    in_i   : in  std_ulogic_vector(3 downto 0);
    out_o  : out std_ulogic_vector(3 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_demote_p1_cut is
  type mem_t is array (0 to 64) of std_ulogic_vector(3 downto 0);
  signal mem_r  : mem_t;
  signal wptr_r : unsigned(0 downto 0) := (others => '0');
  signal rptr_r : unsigned(0 downto 0) := (others => '0');
begin
  process(clk_i, rstn_i)
  begin
    if rstn_i = '0' then
      wptr_r <= (others => '0');
      rptr_r <= (others => '0');
    elsif rising_edge(clk_i) then
      mem_r(to_integer(wptr_r)) <= in_i;
      wptr_r <= wptr_r + 1;
      rptr_r <= wptr_r;
    end if;
  end process;

  out_o <= mem_r(to_integer(rptr_r)) when rstn_i = '1' else (others => '0');
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_demote_p1_partial is
  port (
    clk_i  : in  std_ulogic;
    rstn_i : in  std_ulogic;
    lo_i   : in  std_ulogic_vector(3 downto 0);
    hi_i   : in  std_ulogic_vector(3 downto 0);
    bus_o  : out std_ulogic_vector(7 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_demote_p1_partial is
  signal bus_s : std_ulogic_vector(7 downto 0) := (others => '0');
  signal hi_r  : std_ulogic_vector(3 downto 0) := (others => '0');
begin
  -- Cutout drives proper sub-slice bus_s(3 downto 0)
  u_cut: entity work.vhdl_svcore_demote_p1_cut
    port map (
      clk_i  => clk_i,
      rstn_i => rstn_i,
      in_i   => lo_i,
      out_o  => bus_s(3 downto 0)
    );

  -- Core drives upper sub-slice bus_s(7 downto 4)
  process(clk_i, rstn_i)
  begin
    if rstn_i = '0' then
      hi_r <= (others => '0');
    elsif rising_edge(clk_i) then
      hi_r <= hi_i;
    end if;
  end process;
  bus_s(7 downto 4) <= hi_r;

  -- Observer reads the whole 8-bit bus_s
  obs_p: process(bus_s)
  begin
    bus_o <= bus_s;
  end process;
end architecture;

--------------------------------------------------------------------------------
-- Testbench
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_demote_p1_tb is
end entity;

architecture sim of vhdl_svcore_demote_p1_tb is
  signal clk     : std_ulogic := '0';
  signal rstn    : std_ulogic := '0';
  signal done    : boolean := false;

  -- Pure-FF
  signal ff_en   : std_ulogic := '0';
  signal ff_da   : std_ulogic_vector(7 downto 0) := x"00";
  signal ff_db   : std_ulogic_vector(7 downto 0) := x"00";
  signal ff_qa   : std_ulogic_vector(7 downto 0);
  signal ff_qb   : std_ulogic_vector(7 downto 0);
  signal ff_v    : std_ulogic;

  -- Chain
  signal ch_a    : std_ulogic_vector(7 downto 0) := x"00";
  signal ch_b    : std_ulogic_vector(7 downto 0) := x"00";
  signal ch_t    : std_ulogic_vector(7 downto 0) := x"00";
  signal ch_qc2  : std_ulogic_vector(7 downto 0);
  signal ch_qc3  : std_ulogic_vector(7 downto 0);
  signal ch_qt   : std_ulogic_vector(7 downto 0);

  -- Partial cutout
  signal pt_lo   : std_ulogic_vector(3 downto 0) := x"0";
  signal pt_hi   : std_ulogic_vector(3 downto 0) := x"0";
  signal pt_bus  : std_ulogic_vector(7 downto 0);
begin
  clk <= not clk after 5 ns when not done else '0';

  u_pure_ff: entity work.vhdl_svcore_demote_p1_ff
    port map (
      clk_i   => clk,
      rstn_i  => rstn,
      en_i    => ff_en,
      d_a_i   => ff_da,
      d_b_i   => ff_db,
      q_a_o   => ff_qa,
      q_b_o   => ff_qb,
      valid_o => ff_v
    );

  u_chain: entity work.vhdl_svcore_demote_p1_chain
    port map (
      clk_i   => clk,
      rstn_i  => rstn,
      a_i     => ch_a,
      b_i     => ch_b,
      taint_i => ch_t,
      q_c2_o  => ch_qc2,
      q_c3_o  => ch_qc3,
      q_t_o   => ch_qt
    );

  u_partial: entity work.vhdl_svcore_demote_p1_partial
    port map (
      clk_i  => clk,
      rstn_i => rstn,
      lo_i   => pt_lo,
      hi_i   => pt_hi,
      bus_o  => pt_bus
    );

  mon: process(clk)
  begin
    if rising_edge(clk) then
      if rstn = '1' then
        if ff_v = '1' then
          report "FF qa=" & to_hstring(ff_qa) & " qb=" & to_hstring(ff_qb);
        end if;
        report "CH c2=" & to_hstring(ch_qc2) & " c3=" & to_hstring(ch_qc3)
          & " t=" & to_hstring(ch_qt)
          & " PT bus=" & to_hstring(pt_bus);
      end if;
    end if;
  end process;

  stim: process
  begin
    rstn <= '0';
    for i in 0 to 4 loop
      wait until rising_edge(clk);
    end loop;
    wait until falling_edge(clk);
    rstn <= '1';

    -- Run enough clean cycles to promote u_pure_ff and u_chain
    for i in 1 to 20 loop
      wait until falling_edge(clk);
      ff_en <= '1';
      ff_da <= std_ulogic_vector(to_unsigned(i, 8));
      ff_db <= std_ulogic_vector(to_unsigned(i * 3, 8));
      ch_a  <= std_ulogic_vector(to_unsigned(i * 5, 8));
      ch_b  <= std_ulogic_vector(to_unsigned(i * 7, 8));
      ch_t  <= std_ulogic_vector(to_unsigned(i, 8));
      pt_lo <= std_ulogic_vector(to_unsigned(i mod 16, 4));
      pt_hi <= std_ulogic_vector(to_unsigned((i * 3) mod 16, 4));
    end loop;

    -- Case 1 & 2: rising edge with simultaneous clean change + clean -> 'X'
    wait until falling_edge(clk);
    ff_en <= '1';
    ff_da <= x"A5";
    ff_db <= x"5A";
    ch_a  <= x"12";
    ch_b  <= x"34";
    ch_t  <= x"77";
    pt_lo <= x"C";
    pt_hi <= x"9";

    wait until rising_edge(clk);
    -- Simultaneous post-edge transitions on the exact rising clock edge
    ff_da <= x"EE";
    ff_db <= (others => 'X');
    ch_a  <= x"F0";
    ch_b  <= x"0F";
    ch_t  <= (others => 'X');
    pt_lo <= x"3";
    pt_hi <= x"6";

    wait until falling_edge(clk);
    ff_db <= x"22";
    ch_t  <= x"11";
    for i in 0 to 8 loop
      wait until falling_edge(clk);
      ff_da <= std_ulogic_vector(to_unsigned(16#40# + i, 8));
      ff_db <= std_ulogic_vector(to_unsigned(16#80# + i, 8));
      ch_a  <= std_ulogic_vector(to_unsigned(16#20# + i * 2, 8));
      ch_b  <= std_ulogic_vector(to_unsigned(16#10# + i, 8));
      pt_lo <= std_ulogic_vector(to_unsigned(i mod 16, 4));
      pt_hi <= std_ulogic_vector(to_unsigned((i + 5) mod 16, 4));
    end loop;

    report "DONE";
    done <= true;
    wait;
  end process;
end architecture;
