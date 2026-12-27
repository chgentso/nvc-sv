-- Round-2 audit regression tests:
--   1. Same-delta clk + X on a multi-domain rt_super_domain_t (T=1 and T=4 MT)
--   2. Internal derived clock (clk_div) and reset-sync FF (rst_sync) across
--      promote -> unrelated X demote (no phantom edges)
--   3. Multi-bit clock vector clks(1 downto 0) + 'H'->'1'/'L'->'0' (no phantom edges)
--   4. Large region (> 256 FF banks and x_bit_overflow) promote -> demote -> re-promote
--   5. Same-delta comb X-taint demotion with triggered_clks handoff
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 1. Super-domain with 20 FF domains (exercises T=4 try_mt path too)
entity r2_sdom_child is
  port (
    clk : in  std_logic;
    rst : in  std_logic;
    d   : in  std_logic_vector(3 downto 0);
    q   : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of r2_sdom_child is
  signal r : std_logic_vector(3 downto 0) := (others => '0');
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r <= (others => '0');
      else
        r <= d;
      end if;
    end if;
  end process;
  q <= r;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity r2_sdom_dut is
  port (
    clk : in  std_logic;
    rst : in  std_logic;
    d   : in  std_logic_vector(3 downto 0);
    q0  : out std_logic_vector(3 downto 0);
    q19 : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of r2_sdom_dut is
  type vec_arr_t is array (0 to 19) of std_logic_vector(3 downto 0);
  signal qs : vec_arr_t;
begin
  gen_c : for i in 0 to 19 generate
    u_c : entity work.r2_sdom_child
      port map (
        clk => clk,
        rst => rst,
        d   => d,
        q   => qs(i)
      );
  end generate;
  q0  <= qs(0);
  q19 <= qs(19);
end architecture;

-- 2. Internal derived clock FF & reset-sync FF
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity r2_derived_clk_dut is
  port (
    clk     : in  std_logic;
    rst     : in  std_logic;
    din     : in  std_logic;
    div_cnt : out std_logic_vector(3 downto 0);
    rst_q   : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of r2_derived_clk_dut is
  signal clk_div  : std_logic := '0';
  signal rst_sync : std_logic := '1';
  signal cnt      : unsigned(3 downto 0) := (others => '0');
  signal rq       : unsigned(3 downto 0) := (others => '0');
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        clk_div  <= '0';
        rst_sync <= '1';
      else
        clk_div  <= not clk_div;
        rst_sync <= '0';
      end if;
    end if;
  end process;

  process (clk_div)
  begin
    if rising_edge(clk_div) then
      if rst = '1' then
        cnt <= (others => '0');
      else
        cnt <= cnt + 1;
      end if;
    end if;
  end process;

  process (clk, rst_sync)
  begin
    if rst_sync = '1' then
      rq <= (others => '0');
    elsif rising_edge(clk) then
      if din = '1' then
        rq <= rq + 1;
      end if;
    end if;
  end process;

  div_cnt <= std_logic_vector(cnt);
  rst_q   <= std_logic_vector(rq);
end architecture;

-- 3. Multi-bit clock vector + 'H'->'1'/'L'->'0'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity r2_clkvec_dut is
  port (
    clks : in  std_logic_vector(1 downto 0);
    rst  : in  std_logic;
    d    : in  std_logic;
    cnt0 : out std_logic_vector(3 downto 0);
    cnt1 : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of r2_clkvec_dut is
  signal c0 : unsigned(3 downto 0) := (others => '0');
  signal c1 : unsigned(3 downto 0) := (others => '0');
begin
  process (clks(0))
  begin
    if rising_edge(clks(0)) then
      if rst = '1' then
        c0 <= (others => '0');
      elsif d = '1' then
        c0 <= c0 + 1;
      end if;
    end if;
  end process;

  process (clks(1))
  begin
    if rising_edge(clks(1)) then
      if rst = '1' then
        c1 <= (others => '0');
      elsif d = '1' then
        c1 <= c1 + 1;
      end if;
    end if;
  end process;

  cnt0 <= std_logic_vector(c0);
  cnt1 <= std_logic_vector(c1);
end architecture;

-- 4. Large region (> 256 FF banks and x_bit_overflow)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity r2_big_bank_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of r2_big_bank_dut is
  type byte_arr_t is array (0 to 279) of std_logic_vector(7 downto 0);
  signal regs : byte_arr_t := (others => (others => '0'));
  signal comb : byte_arr_t;
begin
  gen_b : for i in 0 to 279 generate
    comb(i) <= din xor std_logic_vector(to_unsigned(i mod 256, 8));
    process (clk)
    begin
      if rising_edge(clk) then
        if rst = '1' then
          regs(i) <= (others => '0');
        else
          regs(i) <= comb(i);
        end if;
      end if;
    end process;
  end generate;

  dout <= regs(0) xor regs(279);
end architecture;

-- 5. Same-delta comb X-taint demotion with triggered_clks
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity r2_comb_x_dut is
  port (
    clk : in  std_logic;
    rst : in  std_logic;
    sel : in  std_logic;
    d   : in  std_logic_vector(3 downto 0);
    y   : out std_logic_vector(3 downto 0);
    q   : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of r2_comb_x_dut is
  signal r : unsigned(3 downto 0) := (others => '0');
begin
  y <= d when sel = '0' else (others => 'Z');
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r <= (others => '0');
      else
        r <= r + 1;
      end if;
    end if;
  end process;
  q <= std_logic_vector(r);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_r2_audit1_tb is
end entity;

architecture sim of vhdl_svcore_r2_audit1_tb is
  signal clk     : std_logic := '0';
  signal rst     : std_logic := '1';
  signal sd_d    : std_logic_vector(3 downto 0) := x"1";
  signal sd_q0   : std_logic_vector(3 downto 0);
  signal sd_q19  : std_logic_vector(3 downto 0);

  signal dc_din  : std_logic := '1';
  signal dc_div  : std_logic_vector(3 downto 0);
  signal dc_rstq : std_logic_vector(3 downto 0);

  signal clks    : std_logic_vector(1 downto 0) := "10";
  signal cv_d    : std_logic := '1';
  signal cv_c0   : std_logic_vector(3 downto 0);
  signal cv_c1   : std_logic_vector(3 downto 0);

  signal big_din : std_logic_vector(7 downto 0) := x"12";
  signal big_out : std_logic_vector(7 downto 0);

  signal cx_sel  : std_logic := '0';
  signal cx_d    : std_logic_vector(3 downto 0) := x"5";
  signal cx_y    : std_logic_vector(3 downto 0);
  signal cx_q    : std_logic_vector(3 downto 0);
begin
  u_sdom : entity work.r2_sdom_dut
    port map (clk => clk, rst => rst, d => sd_d, q0 => sd_q0, q19 => sd_q19);

  u_dclk : entity work.r2_derived_clk_dut
    port map (clk => clk, rst => rst, din => dc_din, div_cnt => dc_div, rst_q => dc_rstq);

  u_cvec : entity work.r2_clkvec_dut
    port map (clks => clks, rst => rst, d => cv_d, cnt0 => cv_c0, cnt1 => cv_c1);

  u_big  : entity work.r2_big_bank_dut
    port map (clk => clk, rst => rst, din => big_din, dout => big_out);

  u_cx   : entity work.r2_comb_x_dut
    port map (clk => clk, rst => rst, sel => cx_sel, d => cx_d, y => cx_y, q => cx_q);

  process
    procedure tick is
    begin
      wait for 5 ns;
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
    end procedure;
  begin
    -- Reset + warmup so all 5 regions promote
    tick;
    tick;
    rst <= '0';
    for i in 0 to 5 loop
      tick;
    end loop;
    report "WARM sd0=" & to_hstring(sd_q0) & " sd19=" & to_hstring(sd_q19)
         & " div=" & to_hstring(dc_div) & " rstq=" & to_hstring(dc_rstq)
         & " big=" & to_hstring(big_out) & " cxq=" & to_hstring(cx_q);

    -- P0-R2-1: Same-delta clk + X on super_domain (also hits big + comb_x!)
    wait for 5 ns;
    sd_d    <= "XXXX";
    big_din <= "XXXXXXXX";
    cx_sel  <= '1';
    clk     <= '1';
    wait for 5 ns;
    clk     <= '0';
    report "SD_CLK_X sd0=" & to_hstring(sd_q0) & " sd19=" & to_hstring(sd_q19)
         & " big=" & to_hstring(big_out) & " cxy=" & to_hstring(cx_y)
         & " cxq=" & to_hstring(cx_q);

    -- P0-R2-2: Derived clock + unrelated non-clock X demote (no phantom edges!)
    wait for 5 ns;
    dc_din <= 'X';
    wait for 5 ns;
    report "DCLK_NONCLK_X div=" & to_hstring(dc_div) & " rstq=" & to_hstring(dc_rstq);

    -- Recover and re-promote all regions (exercises P0-R2-3 & P0-R2-4!)
    sd_d    <= x"9";
    big_din <= x"A5";
    cx_sel  <= '0';
    dc_din  <= '1';
    for i in 0 to 5 loop
      tick;
    end loop;
    report "REPROM sd0=" & to_hstring(sd_q0) & " sd19=" & to_hstring(sd_q19)
         & " div=" & to_hstring(dc_div) & " rstq=" & to_hstring(dc_rstq)
         & " big=" & to_hstring(big_out) & " cxq=" & to_hstring(cx_q);

    -- P0-R2-2: Multi-bit clock vector edge (bit 0 rises while bit 1 stays '1')
    -- plus 'H'->'1' / 'L'->'0' (no phantom edges!)
    clks <= "10";
    wait for 5 ns;
    clks <= "11";
    wait for 5 ns;
    clks <= "HL";
    wait for 5 ns;
    cv_d <= 'X';
    clks <= "10";
    wait for 5 ns;
    report "CVEC c0=" & to_hstring(cv_c0) & " c1=" & to_hstring(cv_c1);

    -- Final clean update after re-promotion on big region (checks ff_dirty_words)
    big_din <= x"3C";
    tick;
    report "BIG_AFTER big=" & to_hstring(big_out);
    report "DONE";
    wait;
  end process;
end architecture;
