-- Regression test for P0-2 and P0-3:
--   P0-2: 64-iteration conditional bit-update loop + bit extract must
--         elaborate in O(N) time (no exponential vc_extract recursion).
--   P0-3: Conditional composite variable assignment without else and with
--         self-reference must preserve pre-statement cur_v.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity audit_bitloop_dut is
   port (
      clk     : in  std_ulogic;
      rst_n   : in  std_ulogic;
      en      : in  std_ulogic_vector(63 downto 0);
      d       : in  std_ulogic_vector(63 downto 0);
      sel     : in  std_ulogic;
      x_in    : in  std_ulogic_vector(7 downto 0);
      y_in    : in  std_ulogic_vector(7 downto 0);
      bit0_o  : out std_ulogic;
      bit63_o : out std_ulogic;
      rec_a_o : out std_ulogic_vector(7 downto 0);
      rec_b_o : out std_ulogic_vector(7 downto 0)
   );
end entity;

architecture rtl of audit_bitloop_dut is
   type pair_t is record
      a : std_ulogic_vector(7 downto 0);
      b : std_ulogic_vector(7 downto 0);
   end record;

   signal b0_r, b63_r : std_ulogic;
   signal rec_r       : pair_t;
   signal vec_r       : std_ulogic_vector(63 downto 0);
begin
   -- P0-2: 64-iteration conditional bit-update loop + bit extracts
   p_bits : process(clk, rst_n)
      variable v : std_ulogic_vector(63 downto 0);
   begin
      if rst_n = '0' then
         vec_r <= (others => '0');
         b0_r  <= '0';
         b63_r <= '0';
      elsif rising_edge(clk) then
         v := vec_r;
         for i in 0 to 63 loop
            if en(i) = '1' then
               v(i) := d(i);
            end if;
         end loop;
         vec_r <= v;
         b0_r  <= v(0);
         b63_r <= v(63);
      end if;
   end process;

   -- P0-3: conditional composite variable assignment (no else + self-ref)
   p_rec : process(clk, rst_n)
      variable vr : pair_t;
   begin
      if rst_n = '0' then
         rec_r <= (a => (others => '0'), b => (others => '0'));
      elsif rising_edge(clk) then
         vr := (a => x_in, b => y_in);
         vr := (a => vr.b, b => vr.a) when vr.a(0) = '1';
         vr := (a => vr.a, b => not vr.b) when sel = '1' else vr;
         rec_r <= vr;
      end if;
   end process;

   bit0_o  <= b0_r;
   bit63_o <= b63_r;
   rec_a_o <= rec_r.a;
   rec_b_o <= rec_r.b;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_bitloop1 is
end entity;

architecture tb of vhdl_svcore_bitloop1 is
   signal clk     : std_ulogic := '0';
   signal rst_n   : std_ulogic := '0';
   signal en      : std_ulogic_vector(63 downto 0) := (others => '0');
   signal d       : std_ulogic_vector(63 downto 0) := (others => '0');
   signal sel     : std_ulogic := '0';
   signal x_in    : std_ulogic_vector(7 downto 0) := (others => '0');
   signal y_in    : std_ulogic_vector(7 downto 0) := (others => '0');
   signal bit0_o  : std_ulogic;
   signal bit63_o : std_ulogic;
   signal rec_a_o : std_ulogic_vector(7 downto 0);
   signal rec_b_o : std_ulogic_vector(7 downto 0);
begin
   dut : entity work.audit_bitloop_dut
      port map (
         clk     => clk,
         rst_n   => rst_n,
         en      => en,
         d       => d,
         sel     => sel,
         x_in    => x_in,
         y_in    => y_in,
         bit0_o  => bit0_o,
         bit63_o => bit63_o,
         rec_a_o => rec_a_o,
         rec_b_o => rec_b_o
      );

   stim : process
      procedure tick is
      begin
         clk <= '0'; wait for 5 ns;
         clk <= '1'; wait for 5 ns;
      end procedure;
   begin
      rst_n <= '0';
      tick; tick;
      rst_n <= '1';

      for i in 0 to 15 loop
         en   <= std_ulogic_vector(to_unsigned(i * 17, 64));
         d    <= std_ulogic_vector(to_unsigned(i * 251 + 1, 64));
         sel  <= to_unsigned(i, 4)(0);
         x_in <= std_ulogic_vector(to_unsigned(i * 3, 8));
         y_in <= std_ulogic_vector(to_unsigned(i * 5 + 7, 8));
         tick;
         report "T=" & integer'image(i)
            & " b0=" & to_string(bit0_o)
            & " b63=" & to_string(bit63_o)
            & " a=" & to_hstring(rec_a_o)
            & " b=" & to_hstring(rec_b_o);
      end loop;

      report "PASS vhdl_svcore_bitloop1";
      wait;
   end process;
end architecture;
