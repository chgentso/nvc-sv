library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package vhdl_svcore1_pkg is
  type lane_req_t is record
    en   : std_ulogic;
    addr : std_ulogic_vector(3 downto 0);
    data : std_ulogic_vector(7 downto 0);
  end record;

  type lane_rsp_t is record
    val   : std_ulogic_vector(7 downto 0);
    valid : std_ulogic;
  end record;
end package;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.vhdl_svcore1_pkg.all;

entity vhdl_svcore1_obs is
  port (
    clk_i : in std_ulogic;
    rsp_i : in lane_rsp_t
  );
end entity;

architecture rtl of vhdl_svcore1_obs is
begin
  assert false report "OBS_BANNER_T0" severity note;
  p_obs: process(clk_i)
  begin
    if rising_edge(clk_i) then
      if rsp_i.valid = '1' then
        report "OBS_VAL=" & integer'image(to_integer(unsigned(rsp_i.val)));
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.vhdl_svcore1_pkg.all;

entity vhdl_svcore1_sub is
  port (
    clk_i : in  std_ulogic;
    rst_i : in  std_ulogic;
    req_i : in  lane_req_t;
    rsp_o : out lane_rsp_t
  );
end entity;

architecture rtl of vhdl_svcore1_sub is
  type rom16_t is array (0 to 15) of std_ulogic_vector(7 downto 0);
  constant sbox_c : rom16_t := (
    x"63", x"7C", x"77", x"7B", x"F2", x"6B", x"6F", x"C5",
    x"30", x"01", x"67", x"2B", x"FE", x"D7", x"AB", x"76"
  );

  type ram128_t is array (0 to 127) of std_ulogic_vector(7 downto 0);
  signal mem : ram128_t := (others => (others => '0'));
  signal q_val : std_ulogic_vector(7 downto 0) := (others => '0');
  signal q_vld : std_ulogic := '0';
  signal slice_chain : std_ulogic_vector(15 downto 0) := (others => '0');
begin
  -- Chained conditional slice updates (regression guard for vc_extract DAG blowup)
  p_slice: process(all)
    variable tmp : std_ulogic_vector(15 downto 0);
  begin
    tmp := (others => '0');
    for i in 0 to 15 loop
      if req_i.data(i mod 8) = '1' then
        tmp(i) := req_i.en;
      end if;
    end loop;
    slice_chain <= tmp;
  end process;

  p_seq: process(clk_i, rst_i)
    variable idx : integer;
    variable rot : std_ulogic_vector(7 downto 0);
  begin
    if rst_i = '1' then
      q_val <= (others => '0');
      q_vld <= '0';
    elsif rising_edge(clk_i) then
      idx := to_integer(unsigned(req_i.addr));
      rot := std_ulogic_vector(rotate_left(unsigned(sbox_c(idx)), 1));
      if req_i.en = '1' then
        mem(idx) <= rot xor req_i.data xor slice_chain(7 downto 0);
        q_val <= mem(idx) xor rot;
        q_vld <= '1';
      else
        q_vld <= '0';
      end if;
    end if;
  end process;

  rsp_o.val   <= q_val;
  rsp_o.valid <= q_vld;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.vhdl_svcore1_pkg.all;

entity vhdl_svcore1_dut is
  port (
    clk_i       : in  std_ulogic;
    rst_i       : in  std_ulogic;
    req_i       : in  lane_req_t;
    rsp_o       : out lane_rsp_t;
    u_and0_o    : out std_ulogic;
    u_or1_o     : out std_ulogic;
    uninit_q_o  : out std_ulogic;
    re_cnt_o    : out unsigned(3 downto 0);
    ev_cnt_o    : out unsigned(3 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore1_dut is
  signal u_sig    : std_ulogic;
  signal uninit_q : std_ulogic;
  signal re_cnt   : unsigned(3 downto 0) := (others => '0');
  signal ev_cnt   : unsigned(3 downto 0) := (others => '0');
  signal sub_rsp  : lane_rsp_t;
begin
  -- Exact IEEE 1164 rising_edge ('U'->'1' is FALSE) vs clk'event and clk='1' ('U'->'1' is TRUE)
  p_re: process(clk_i)
  begin
    if rising_edge(clk_i) then
      re_cnt <= re_cnt + 1;
    end if;
  end process;

  p_ev: process(clk_i)
  begin
    if clk_i'event and clk_i = '1' then
      ev_cnt <= ev_cnt + 1;
    end if;
  end process;

  -- Uninitialized FF output stays 'U' at t=0
  p_uninit: process(clk_i)
  begin
    if rising_edge(clk_i) then
      if req_i.en = '1' then
        uninit_q <= '1';
      end if;
    end if;
  end process;

  u_and0_o   <= '0' and u_sig;
  u_or1_o    <= '1' or u_sig;
  uninit_q_o <= uninit_q;
  re_cnt_o   <= re_cnt;
  ev_cnt_o   <= ev_cnt;

  u_sub: entity work.vhdl_svcore1_sub
    port map (
      clk_i => clk_i,
      rst_i => rst_i,
      req_i => req_i,
      rsp_o => sub_rsp
    );

  -- Read-only child cutout observer
  u_obs: entity work.vhdl_svcore1_obs
    port map (
      clk_i => clk_i,
      rsp_i => sub_rsp
    );

  rsp_o <= sub_rsp;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

-- 9-state tri-state entity (must stay out of 4-state svcore)
entity vhdl_svcore1_tri is
  port (
    en_i  : in  std_logic;
    d_i   : in  std_logic;
    bus_o : out std_logic
  );
end entity;

architecture rtl of vhdl_svcore1_tri is
begin
  bus_o <= d_i when en_i = '1' else 'Z';
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.vhdl_svcore1_pkg.all;

entity vhdl_svcore1 is
end entity;

architecture tb of vhdl_svcore1 is
  signal clk      : std_ulogic;  -- starts at 'U'
  signal rst      : std_ulogic := '0';
  signal req      : lane_req_t := (en => '0', addr => (others => '0'), data => (others => '0'));
  signal rsp      : lane_rsp_t;
  signal u_and0   : std_ulogic;
  signal u_or1    : std_ulogic;
  signal uninit_q : std_ulogic;
  signal re_cnt   : unsigned(3 downto 0);
  signal ev_cnt   : unsigned(3 downto 0);
  signal tri_en   : std_logic := '0';
  signal tri_d    : std_logic := '1';
  signal tri_bus  : std_logic;
begin
  u_dut: entity work.vhdl_svcore1_dut
    port map (
      clk_i      => clk,
      rst_i      => rst,
      req_i      => req,
      rsp_o      => rsp,
      u_and0_o   => u_and0,
      u_or1_o    => u_or1,
      uninit_q_o => uninit_q,
      re_cnt_o   => re_cnt,
      ev_cnt_o   => ev_cnt
    );

  u_tri: entity work.vhdl_svcore1_tri
    port map (
      en_i  => tri_en,
      d_i   => tri_d,
      bus_o => tri_bus
    );

  p_stim: process
  begin
    wait for 1 ns;
    assert u_and0 = '0' report "u_and0 mismatch" severity failure;
    assert u_or1 = '1' report "u_or1 mismatch" severity failure;
    assert uninit_q = 'U' report "uninit_q not U at t=0" severity failure;
    assert tri_bus = 'Z' report "tri_bus not Z" severity failure;

    -- Transition 'U' -> '1': rising_edge MUST be false, clk'event and clk='1' MUST be true
    clk <= '1';
    wait for 5 ns;
    assert re_cnt = 0 report "rising_edge fired on U->1" severity failure;
    assert ev_cnt = 1 report "clk'event and clk='1' missed U->1" severity failure;

    -- Now drive normal clocks + requests
    rst <= '1';
    clk <= '0';
    wait for 5 ns;
    rst <= '0';
    for c in 0 to 7 loop
      req.en   <= '1';
      req.addr <= std_ulogic_vector(to_unsigned(c, 4));
      req.data <= std_ulogic_vector(to_unsigned(c * 17 + 3, 8));
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
      wait for 5 ns;
    end loop;

    tri_en <= '1';
    wait for 1 ns;
    assert tri_bus = '1' report "tri_bus not 1" severity failure;
    assert re_cnt = 8 report "re_cnt mismatch" severity failure;
    assert ev_cnt = 9 report "ev_cnt mismatch" severity failure;
    assert uninit_q = '1' report "uninit_q not updated" severity failure;

    report "DONE";
    wait;
  end process;
end architecture;
