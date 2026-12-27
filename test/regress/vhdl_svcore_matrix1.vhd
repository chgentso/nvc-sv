-- State-matrix regression test for VHDL svcore 9-state fallback & 2-state
-- promotion/demotion covering:
--  1. Slice-driven FFs (bit_off > 0) pack/unpack integrity
--  2. Unpacked arrays and records of integer/enum (CORE_VS_SCALAR_INT)
--  3. Same-delta clock edge + 'X' input demotion (clk <= '1'; din <= 'X')
--  4. Shared-clock super-domain muting + NBA-phase demotion
--  5. Dynamic interior force/release after promotion
--  6. Pure-clock 'X' transition demotion + root observer & cutout in -e/-r

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 1. Slice-driven FF (r(3 downto 0) clocked -> bit_off = 4 in 7 downto 0)
entity slice_ff_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of slice_ff_dut is
  signal r : std_logic_vector(7 downto 0) := x"A0";
begin
  r(7 downto 4) <= din(7 downto 4);
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r(3 downto 0) <= x"5";
      else
        r(3 downto 0) <= std_logic_vector(unsigned(r(3 downto 0)) + unsigned(din(3 downto 0)));
      end if;
    end if;
  end process;
  dout <= r;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

-- 2. Unpacked array of integer + enum (CORE_VS_SCALAR_INT)
entity int_arr_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(3 downto 0);
    dout : out integer
  );
end entity;

architecture rtl of int_arr_dut is
  type int_arr_t is array (0 to 3) of integer;
  type state_t is (S_IDLE, S_RUN, S_HOLD);
  signal arr : int_arr_t := (10, 20, 30, 40);
  signal st  : state_t := S_IDLE;
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        arr(0) <= 10;
        arr(1) <= 20;
        arr(2) <= 30;
        arr(3) <= 40;
        st <= S_IDLE;
      else
        if din(0) = '1' then
          arr(2) <= arr(2) + 3;
          st <= S_RUN;
        elsif din(0) = '0' then
          arr(2) <= arr(2) + 1;
          st <= S_HOLD;
        end if;
      end if;
    end if;
  end process;
  dout <= arr(2) + 100 when st = S_RUN else arr(2);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 3. Same-delta clock edge + 'X' input demotion
entity same_delta_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of same_delta_dut is
  signal q : std_logic_vector(7 downto 0) := x"00";
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q <= x"01";
      else
        q <= din;
      end if;
    end if;
  end process;
  dout <= q;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 4. Shared-clock multi-block DUT (super-domain + cutout + root observer)
entity sdom_leaf is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of sdom_leaf is
  signal r : unsigned(7 downto 0) := x"00";
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r <= x"00";
      else
        r <= r + unsigned(din);
      end if;
    end if;
  end process;
  dout <= std_logic_vector(r);
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity sdom_cutout is
  port (
    clk : in std_logic;
    val : in std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of sdom_cutout is
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if val = x"FF" then
        report "CUTOUT_HIT";
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity sdom_top_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of sdom_top_dut is
  signal q0, q1, q2, q3 : std_logic_vector(7 downto 0);
begin
  u0 : entity work.sdom_leaf port map (clk, rst, din, q0);
  u1 : entity work.sdom_leaf port map (clk, rst, q0,  q1);
  u2 : entity work.sdom_leaf port map (clk, rst, q1,  q2);
  u3 : entity work.sdom_leaf port map (clk, rst, q2,  q3);
  u_cut : entity work.sdom_cutout port map (clk, q3);

  -- Root read-only observer process
  p_obs : process (clk) is
  begin
    if rising_edge(clk) then
      if q3 = x"FE" then
        report "OBS_HIT";
      end if;
    end if;
  end process;

  dout <= q0 xor q1 xor q2 xor q3;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- 5. Interior force/release after promotion
entity force_int_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of force_int_dut is
  signal cnt : std_logic_vector(7 downto 0) := x"00";
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        cnt <= x"00";
      else
        cnt <= std_logic_vector(unsigned(cnt) + 1);
      end if;
    end if;
  end process;
  dout <= cnt;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_matrix1_tb is end entity;

architecture sim of vhdl_svcore_matrix1_tb is
  signal clk     : std_logic := '0';
  signal clk_x   : std_logic := '0';
  signal rst     : std_logic := '1';
  signal din_sl  : std_logic_vector(7 downto 0) := x"A1";
  signal dout_sl : std_logic_vector(7 downto 0);
  signal din_ia  : std_logic_vector(3 downto 0) := x"1";
  signal dout_ia : integer;
  signal din_sd  : std_logic_vector(7 downto 0) := x"03";
  signal dout_sd : std_logic_vector(7 downto 0);
  signal din_dm  : std_logic_vector(7 downto 0) := x"01";
  signal dout_dm : std_logic_vector(7 downto 0);
  signal dout_fi : std_logic_vector(7 downto 0);
  signal dout_cx : std_logic_vector(7 downto 0);
begin
  u_slice : entity work.slice_ff_dut   port map (clk, rst, din_sl, dout_sl);
  u_int   : entity work.int_arr_dut    port map (clk, rst, din_ia, dout_ia);
  u_sdel  : entity work.same_delta_dut port map (clk, rst, din_sd, dout_sd);
  u_sdom  : entity work.sdom_top_dut   port map (clk, rst, din_dm, dout_dm);
  u_force : entity work.force_int_dut  port map (clk, rst, dout_fi);
  u_clkx  : entity work.force_int_dut  port map (clk_x, rst, dout_cx);

  stim : process is
    procedure tick is
    begin
      wait for 5 ns;
      clk   <= '1';
      clk_x <= '1';
      wait for 5 ns;
      clk   <= '0';
      clk_x <= '0';
    end procedure;
  begin
    -- Reset for 2 cycles, then run 6 clean cycles so all regions promote
    tick; tick;
    rst <= '0';
    for i in 1 to 6 loop
      tick;
    end loop;
    report "CLEAN sl=" & to_hstring(dout_sl)
         & " ia=" & integer'image(dout_ia)
         & " sd=" & to_hstring(dout_sd)
         & " dm=" & to_hstring(dout_dm)
         & " fi=" & to_hstring(dout_fi)
         & " cx=" & to_hstring(dout_cx);

    -- Test 1 & 2: Inject 'X' to force demote on slice_ff and int_arr, then recover
    din_sl <= "1010XXXX";
    din_ia <= "XXX1";
    wait for 1 ns;
    report "DEMOTE_SL sl=" & to_hstring(dout_sl) & " ia=" & integer'image(dout_ia);
    din_sl <= x"A1";
    din_ia <= x"1";
    tick; tick; tick;
    report "RECOV_SL sl=" & to_hstring(dout_sl) & " ia=" & integer'image(dout_ia);

    -- Test 3: Same-delta rising clock edge + 'X' input on same_delta_dut
    wait for 5 ns;
    din_sd <= (others => 'X');
    clk    <= '1';
    wait for 5 ns;
    report "SAME_DELTA_X sd=" & to_hstring(dout_sd);
    clk    <= '0';
    din_sd <= x"5A";
    tick; tick; tick;
    report "SAME_DELTA_REC sd=" & to_hstring(dout_sd);

    -- Test 4: Super-domain X injection + recovery
    din_dm <= (others => 'X');
    tick;
    report "SDOM_X dm=" & to_hstring(dout_dm);
    rst <= '1'; din_dm <= x"01"; tick;
    rst <= '0'; tick; tick; tick;
    report "SDOM_REC dm=" & to_hstring(dout_dm);

    -- Test 5: Dynamic interior force/release AFTER promotion
    << signal .vhdl_svcore_matrix1_tb.u_force.cnt : std_logic_vector(7 downto 0) >> <= force x"AA";
    wait for 1 ns;
    report "FORCED fi=" & to_hstring(dout_fi);
    tick;
    report "FORCED_CLK fi=" & to_hstring(dout_fi);
    << signal .vhdl_svcore_matrix1_tb.u_force.cnt : std_logic_vector(7 downto 0) >> <= release;
    wait for 1 ns;
    tick; tick;
    report "RELEASED fi=" & to_hstring(dout_fi);

    -- Test 6: Pure-clock 'X' transition demotion
    wait for 5 ns;
    clk_x <= 'X';
    wait for 5 ns;
    clk_x <= '1';
    wait for 5 ns;
    report "CLK_X cx=" & to_hstring(dout_cx);
    clk_x <= '0';
    tick; tick;
    report "CLK_X_REC cx=" & to_hstring(dout_cx);
    wait;
  end process;
end architecture;
