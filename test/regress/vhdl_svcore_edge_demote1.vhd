-- Minimal regression test for demoting a promoted VHDL core region on a
-- rising clock edge when one input transitions clean -> 'X' while another
-- clean input changes simultaneously on the same edge (mirrors the
-- CPU_TRACE_INST pattern).
-- Verifies both:
--   1. FF-only inputs (not in isl->in_sigs) sample the pure pre-edge value
--      rather than post-edge 'X' on the demoting clock edge.
--   2. Internal combinational signals (done/valid) refreshed from pre-edge
--      inputs and unpacked FFs do not drop an event on the demoting edge.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_edge_demote1_dut is
  port (
    clk_i     : in  std_ulogic;
    rstn_i    : in  std_ulogic;
    exec_i    : in  std_ulogic;
    tag_i     : in  std_ulogic_vector(7 downto 0);
    rs1_i     : in  std_ulogic_vector(15 downto 0);
    rs2_i     : in  std_ulogic_vector(15 downto 0);
    valid_o   : out std_ulogic;
    tag_o     : out std_ulogic_vector(7 downto 0);
    rs1_o     : out std_ulogic_vector(15 downto 0);
    rs2_o     : out std_ulogic_vector(15 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_edge_demote1_dut is
  signal arb_state : std_ulogic := '0';
  signal done_c    : std_ulogic;
  signal buf_valid : std_ulogic := '0';
  signal buf_tag   : std_ulogic_vector(7 downto 0) := (others => '0');
  signal buf_rs1   : std_ulogic_vector(15 downto 0) := (others => '0');
  signal buf_rs2   : std_ulogic_vector(15 downto 0) := (others => '0');
begin
  -- Combinational handshake depending on exec_i and arb_state
  done_c <= arb_state and (not exec_i);

  -- FSM + capture FF: rs1_i and rs2_i are FF-only inputs (not read by comb)
  seq_p: process(clk_i, rstn_i)
  begin
    if rstn_i = '0' then
      arb_state <= '0';
      buf_valid <= '0';
      buf_tag   <= (others => '0');
      buf_rs1   <= (others => '0');
      buf_rs2   <= (others => '0');
    elsif rising_edge(clk_i) then
      if exec_i = '1' then
        arb_state <= '1';
      elsif done_c = '1' then
        arb_state <= '0';
      end if;

      buf_valid <= done_c;
      if exec_i = '1' then
        buf_tag <= tag_i;
        buf_rs1 <= rs1_i;
        buf_rs2 <= rs2_i;
      end if;
    end if;
  end process;

  valid_o <= buf_valid;
  tag_o   <= buf_tag;
  rs1_o   <= buf_rs1;
  rs2_o   <= buf_rs2;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_edge_demote1_tb is
end entity;

architecture sim of vhdl_svcore_edge_demote1_tb is
  signal clk     : std_ulogic := '0';
  signal rstn    : std_ulogic := '0';
  signal exec_s  : std_ulogic := '0';
  signal tag_s   : std_ulogic_vector(7 downto 0) := x"00";
  signal rs1_s   : std_ulogic_vector(15 downto 0) := x"0000";
  signal rs2_s   : std_ulogic_vector(15 downto 0) := x"0000";
  signal valid_o : std_ulogic;
  signal tag_o   : std_ulogic_vector(7 downto 0);
  signal rs1_o   : std_ulogic_vector(15 downto 0);
  signal rs2_o   : std_ulogic_vector(15 downto 0);
  signal done    : boolean := false;
begin
  clk <= not clk after 5 ns when not done else '0';

  u_dut: entity work.vhdl_svcore_edge_demote1_dut
    port map (
      clk_i   => clk,
      rstn_i  => rstn,
      exec_i  => exec_s,
      tag_i   => tag_s,
      rs1_i   => rs1_s,
      rs2_i   => rs2_s,
      valid_o => valid_o,
      tag_o   => tag_o,
      rs1_o   => rs1_o,
      rs2_o   => rs2_o
    );

  -- Log every captured pulse just like a CPU trace monitor
  mon: process(clk)
  begin
    if rising_edge(clk) then
      if rstn = '1' and valid_o = '1' then
        report "TRACE tag=" & to_hstring(tag_o)
          & " rs1=" & to_hstring(rs1_o)
          & " rs2=" & to_hstring(rs2_o);
      end if;
    end if;
  end process;

  stim: process
  begin
    rstn   <= '0';
    exec_s <= '0';
    for i in 0 to 4 loop
      wait until rising_edge(clk);
    end loop;
    wait until falling_edge(clk);
    rstn <= '1';

    -- Run clean cycles to promote u_dut
    for i in 1 to 20 loop
      wait until falling_edge(clk);
      exec_s <= '1';
      tag_s  <= std_ulogic_vector(to_unsigned(i, 8));
      rs1_s  <= std_ulogic_vector(to_unsigned(i * 17, 16));
      rs2_s  <= std_ulogic_vector(to_unsigned(i * 31, 16));
      wait until falling_edge(clk);
      exec_s <= '0';
    end loop;

    -- Case A: simultaneous exec_s 1->0 and rs2_s clean->'X' on rising edge
    wait until falling_edge(clk);
    exec_s <= '1';
    tag_s  <= x"A1";
    rs1_s  <= x"1234";
    rs2_s  <= x"0000";
    wait until rising_edge(clk);
    exec_s <= '0';
    rs2_s  <= (others => 'X');
    wait until falling_edge(clk);
    rs2_s  <= x"0000";
    for i in 0 to 12 loop
      wait until rising_edge(clk);
    end loop;

    -- Case B: simultaneous exec_s 0->1 and rs1_s clean->'X' on rising edge
    wait until falling_edge(clk);
    exec_s <= '1';
    tag_s  <= x"B2";
    rs1_s  <= x"0000";
    rs2_s  <= x"5678";
    wait until rising_edge(clk);
    rs1_s  <= (others => 'X');
    wait until falling_edge(clk);
    exec_s <= '0';
    rs1_s  <= x"0000";
    for i in 0 to 12 loop
      wait until rising_edge(clk);
    end loop;

    report "DONE";
    done <= true;
    wait;
  end process;
end architecture;
