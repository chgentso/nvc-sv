library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity psl_fast1_dut is
   port (
      clk     : in  std_logic;
      rst     : in  std_logic;
      en      : in  std_logic;
      abt     : in  std_logic;
      out_val : out std_logic_vector(3 downto 0)
   );
end entity;

architecture rtl of psl_fast1_dut is
   -- Internal signals read ONLY by fused FFs and fused PSL directives
   signal cnt    : unsigned(3 downto 0) := (others => '0');
   signal req    : std_logic := '0';
   signal mid    : std_logic := '0';
   signal ack    : std_logic := '0';
   signal hold_s : std_logic := '1';
   signal pulse  : std_logic := '0';

   default clock is rising_edge(clk);
begin
   p_ff : process (clk) is
   begin
      if rising_edge(clk) then
         if rst = '1' then
            cnt    <= (others => '0');
            req    <= '0';
            mid    <= '0';
            ack    <= '0';
            hold_s <= '1';
            pulse  <= '0';
         elsif en = '1' then
            cnt    <= cnt + 1;
            req    <= '1' when cnt(1 downto 0) = "00" else '0';
            mid    <= req;
            ack    <= mid and not abt;
            hold_s <= '1';
            pulse  <= cnt(0);
         end if;
      end if;
   end process;

   out_val <= std_logic_vector(cnt);

   -- 1. Boolean always
   p_bool : assert always (hold_s = '1');

   -- 2. Overlapping & non-overlapping SERE sequences with repetition
   p_sere_ov  : assert always ({req} |-> {req; mid});
   p_sere_nov : assert always ({req} |=> {mid; ack or prev(abt)});
   p_sere_rep : assert always ({rst = '0' and en = '1'} |-> {hold_s[*2]});

   -- 3. prev / rose / fell / stable on unpublished internal signals
   p_prev   : assert always (mid = '1' -> prev(req) = '1');
   p_prev2  : assert always (ack = '1' -> prev(req, 2) = '1');
   p_rose   : assert always (rose(req) -> mid = '0');
   p_fell   : assert always (fell(req) -> mid = '1');
   p_stable : assert always (rst = '0' -> stable(hold_s));

   -- 4. sync_abort cancels in-flight obligation cleanly when abt = '1'
   p_abort : assert always ({req} |=> {mid; ack}) sync_abort (abt = '1');

   -- 5. Generate-local signal read by fused PSL directive per iteration
   g_chk : for i in 0 to 3 generate
      signal tag : unsigned(3 downto 0);
   begin
      tag <= to_unsigned(i, 4);
      p_gen : assert always ((rst = '0' and en = '1' and cnt = tag) -> next (rst = '1' or en = '0' or cnt = to_unsigned((i + 1) mod 16, 4)));
   end generate;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_island_psl_fast1 is
end entity;

architecture tb of vhdl_island_psl_fast1 is
   signal clk     : std_logic := '0';
   signal rst     : std_logic := '1';
   signal en      : std_logic := '0';
   signal abt     : std_logic := '0';
   signal out_val : std_logic_vector(3 downto 0);
   signal done    : boolean := false;
begin
   dut : entity work.psl_fast1_dut
      port map (
         clk     => clk,
         rst     => rst,
         en      => en,
         abt     => abt,
         out_val => out_val
      );

   p_clk : process is
   begin
      while not done loop
         clk <= '0';
         wait for 5 ns;
         clk <= '1';
         wait for 5 ns;
      end loop;
      wait;
   end process;

   p_stim : process is
   begin
      wait until falling_edge(clk);
      wait until falling_edge(clk);
      rst <= '0';
      en  <= '1';
      for cyc in 0 to 23 loop
         if cyc = 10 then
            abt <= '1';
         else
            abt <= '0';
         end if;
         wait until falling_edge(clk);
      end loop;
      assert out_val = x"8"
         report "unexpected out_val=" & to_hstring(out_val)
         severity failure;
      done <= true;
      wait;
   end process;
end architecture;
