-- Minimal regression test for demoting a promoted VHDL core region that has
-- dirty-cutout child instances whose PORT_OUT drives a parent array signal
-- read by an observer/comb process and whose PORT_IN includes clk/rst.
-- Mirrors the CPU_FRONTEND_INST + prefetch FIFO pattern: on the rising clock
-- edge where an unrelated parent input becomes 'X' while the parent also has
-- a pending FF update (pend=1, apply=1) and the cutout child updates its
-- PORT_OUT, demotion must not overwrite the live cutout-driven parent signal
-- or stale combinational outputs with old core values, and cutout PORT_INs
-- aliasing region inputs must not be re-driven as region outputs.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_cutout_demote1_fifo is
  port (
    clk_i   : in  std_ulogic;
    rstn_i  : in  std_ulogic;
    we_i    : in  std_ulogic;
    wdata_i : in  std_ulogic_vector(7 downto 0);
    rdata_o : out std_ulogic_vector(7 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_cutout_demote1_fifo is
  type mem_t is array (0 to 1) of std_ulogic_vector(7 downto 0);
  signal mem_r  : mem_t := (others => (others => '0'));
  signal wptr_r : unsigned(0 downto 0) := (others => '0');
  signal rptr_r : unsigned(0 downto 0) := (others => '0');
  signal dummy  : std_ulogic := '0';
begin
  -- Make this child a dirty cutout via an unsupported report/wait-free impure
  -- side effect pattern or metavalue op while keeping simulation deterministic.
  process(clk_i, rstn_i)
    variable v : std_ulogic_vector(7 downto 0);
  begin
    if rstn_i = '0' then
      mem_r  <= (others => (others => '0'));
      wptr_r <= (others => '0');
      rptr_r <= (others => '0');
      dummy  <= '0';
    elsif rising_edge(clk_i) then
      if we_i = '1' then
        v := wdata_i;
        mem_r(to_integer(wptr_r)) <= v;
        wptr_r <= wptr_r + 1;
        rptr_r <= wptr_r;
      end if;
      dummy <= not dummy;
    end if;
  end process;

  -- Impure cutout trigger: report statement in a separate clocked process
  process(clk_i)
  begin
    if rising_edge(clk_i) then
      if we_i = '1' and is_x(wdata_i) then
        report "unexpected X on wdata" severity warning;
      end if;
    end if;
  end process;

  rdata_o <= mem_r(to_integer(rptr_r));
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_cutout_demote1_dut is
  port (
    clk_i     : in  std_ulogic;
    rstn_i    : in  std_ulogic;
    en_i      : in  std_ulogic;
    wdata0_i  : in  std_ulogic_vector(7 downto 0);
    wdata1_i  : in  std_ulogic_vector(7 downto 0);
    taint_i   : in  std_ulogic_vector(3 downto 0);
    word_o    : out std_ulogic_vector(15 downto 0);
    state_o   : out std_ulogic_vector(3 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_cutout_demote1_dut is
  type rdata_arr_t is array (0 to 1) of std_ulogic_vector(7 downto 0);
  signal rdata   : rdata_arr_t := (others => (others => '0'));
  signal wdata_a : rdata_arr_t;
  signal we_q    : std_ulogic := '0';
  signal cnt_r   : unsigned(3 downto 0) := (others => '0');
begin
  wdata_a(0) <= wdata0_i;
  wdata_a(1) <= wdata1_i;

  g_buf: for i in 0 to 1 generate
    u_fifo: entity work.vhdl_svcore_cutout_demote1_fifo
      port map (
        clk_i   => clk_i,
        rstn_i  => rstn_i,
        we_i    => we_q,
        wdata_i => wdata_a(i),
        rdata_o => rdata(i)
      );
  end generate;

  process(clk_i)
  begin
    if rising_edge(clk_i) then
      if rstn_i = '0' then
        cnt_r <= (others => '0');
        we_q  <= '0';
      elsif en_i = '1' then
        cnt_r <= cnt_r + 1;
        we_q  <= not we_q;
      end if;
    end if;
  end process;

  -- Combinational output reading the cutout-driven array signal
  word_o  <= rdata(1) & rdata(0);
  state_o <= std_ulogic_vector(cnt_r);

  -- Read-only observer referencing rdata causes vc_obs_mat_visit to inspect it
  obs_p: process(clk_i)
  begin
    if rising_edge(clk_i) then
      if rstn_i = '1' and rdata(0) = x"FF" and rdata(1) = x"FF" then
        assert false report "obs hit" severity warning;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_cutout_demote1_tb is
end entity;

architecture sim of vhdl_svcore_cutout_demote1_tb is
  signal clk     : std_ulogic := '0';
  signal rstn    : std_ulogic := '0';
  signal en      : std_ulogic := '0';
  signal wdata0  : std_ulogic_vector(7 downto 0) := x"11";
  signal wdata1  : std_ulogic_vector(7 downto 0) := x"22";
  signal taint   : std_ulogic_vector(3 downto 0) := "0000";
  signal word_o  : std_ulogic_vector(15 downto 0);
  signal state_o : std_ulogic_vector(3 downto 0);
  signal done    : boolean := false;
begin
  clk <= not clk after 5 ns when not done else '0';

  u_dut: entity work.vhdl_svcore_cutout_demote1_dut
    port map (
      clk_i    => clk,
      rstn_i   => rstn,
      en_i     => en,
      wdata0_i => wdata0,
      wdata1_i => wdata1,
      taint_i  => taint,
      word_o   => word_o,
      state_o  => state_o
    );

  stim: process
  begin
    rstn <= '0';
    en   <= '0';
    for i in 0 to 4 loop
      wait until rising_edge(clk);
    end loop;
    wait until falling_edge(clk);
    rstn <= '1';
    en   <= '1';

    -- Run enough clean cycles to ensure promotion
    for i in 1 to 24 loop
      wait until falling_edge(clk);
      wdata0 <= std_ulogic_vector(to_unsigned((16 + i) mod 256, 8));
      wdata1 <= std_ulogic_vector(to_unsigned((160 + i) mod 256, 8));
    end loop;

    -- Now drive taint_i to 'X' right at a rising edge while we_q is '1' so
    -- the cutout FIFO updates rdata(0/1) on the exact same edge as demotion.
    for k in 0 to 5 loop
      wait until falling_edge(clk);
      wdata0 <= std_ulogic_vector(to_unsigned(64 + k * 5, 8));
      wdata1 <= std_ulogic_vector(to_unsigned(192 + k * 3, 8));
      wait until rising_edge(clk);
      taint <= "XXXX";
      wait for 1 ns;
      report "CHK k=" & integer'image(k)
        & " word=" & to_hstring(word_o)
        & " state=" & to_hstring(state_o);
      wait until falling_edge(clk);
      taint <= "0000";
      for i in 0 to 10 loop
        wait until rising_edge(clk);
      end loop;
      report "POST k=" & integer'image(k)
        & " word=" & to_hstring(word_o)
        & " state=" & to_hstring(state_o);
    end loop;

    report "DONE";
    done <= true;
    wait;
  end process;
end architecture;
