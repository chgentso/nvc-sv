-- Regression test for P1-1 and P1-2:
--   P1-1:
--     * Connected child PORT_IN declaring ':=' 'L' must NOT be rejected.
--     * Open child PORT_IN declaring ':=' 'U' (or 'X') must keep
--       CORE_NET_INIT_STD_U and block 2-state promotion.
--   P1-2:
--     * >64-bit uninitialized 4-state local var leaf must init bits [95:64]
--       to 'U' (not '0').

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity child_conn_l is
   port (
      clk   : in  std_ulogic;
      rst_n : in  std_ulogic;
      in_l  : in  std_ulogic := 'L';
      q_o   : out std_ulogic
   );
end entity;

architecture rtl of child_conn_l is
   signal qr : std_ulogic;
begin
   process(clk, rst_n)
   begin
      if rst_n = '0' then
         qr <= '0';
      elsif rising_edge(clk) then
         qr <= in_l;
      end if;
   end process;
   q_o <= qr;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity top_conn_l is
   port (
      clk   : in  std_ulogic;
      rst_n : in  std_ulogic;
      din   : in  std_ulogic;
      dout  : out std_ulogic
   );
end entity;

architecture rtl of top_conn_l is
begin
   u_c : entity work.child_conn_l
      port map (
         clk   => clk,
         rst_n => rst_n,
         in_l  => din,
         q_o   => dout
      );
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity child_open_u is
   port (
      in_u  : in  std_ulogic := 'U';
      out_u : out std_ulogic
   );
end entity;

architecture rtl of child_open_u is
begin
   out_u <= in_u;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity top_open_u is
   port (
      clk   : in  std_ulogic;
      rst_n : in  std_ulogic;
      din   : in  std_ulogic;
      out_u : out std_ulogic;
      q_o   : out std_ulogic
   );
end entity;

architecture rtl of top_open_u is
   signal u_wire : std_ulogic;
   signal qr     : std_ulogic;
begin
   u_open : entity work.child_open_u
      port map (
         in_u  => open,
         out_u => u_wire
      );

   process(clk, rst_n)
   begin
      if rst_n = '0' then
         qr <= '0';
      elsif rising_edge(clk) then
         qr <= din;
      end if;
   end process;

   out_u <= u_wire;
   q_o   <= qr;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

-- P1-2: >64-bit uninitialized 4-state var leaf bits [95:64] must be 'U'
entity top_wide_var_u is
   port (
      clk   : in  std_ulogic;
      rst_n : in  std_ulogic;
      hi_o  : out std_ulogic
   );
end entity;

architecture rtl of top_wide_var_u is
   signal hi_r : std_ulogic;
begin
   process(clk, rst_n)
      variable wide_v : std_ulogic_vector(95 downto 0);
   begin
      if rst_n = '0' then
         hi_r <= wide_v(80);
      elsif rising_edge(clk) then
         hi_r <= wide_v(80);
      end if;
   end process;
   hi_o <= hi_r;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_svcore_port_init1 is
end entity;

architecture tb of vhdl_svcore_port_init1 is
   signal clk   : std_ulogic := '0';
   signal rst_n : std_ulogic := '0';
   signal din   : std_ulogic := '0';
   signal dout  : std_ulogic;
   signal out_u : std_ulogic;
   signal u_q   : std_ulogic;
   signal hi_o  : std_ulogic;
begin
   dut_l : entity work.top_conn_l
      port map (clk => clk, rst_n => rst_n, din => din, dout => dout);

   dut_u : entity work.top_open_u
      port map (clk => clk, rst_n => rst_n, din => din, out_u => out_u, q_o => u_q);

   dut_w : entity work.top_wide_var_u
      port map (clk => clk, rst_n => rst_n, hi_o => hi_o);

   stim : process
      procedure tick is
      begin
         clk <= '0'; wait for 5 ns;
         clk <= '1'; wait for 5 ns;
      end procedure;
   begin
      rst_n <= '0'; tick; tick;
      rst_n <= '1';
      din <= '1'; tick;
      assert dout = '1' report "dout expected 1 got " & to_string(dout) severity failure;
      din <= '0'; tick;
      assert dout = '0' report "dout expected 0 got " & to_string(dout) severity failure;
      assert out_u = 'U' report "out_u expected U got " & to_string(out_u) severity failure;
      assert hi_o = 'U' report "hi_o expected U got " & to_string(hi_o) severity failure;
      report "PASS vhdl_svcore_port_init1";
      wait;
   end process;
end architecture;
