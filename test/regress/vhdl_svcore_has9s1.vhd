library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_has9s1_dut is
  port (
    clk      : in  std_logic;
    rstn     : in  std_logic;
    en_clean : in  std_logic;
    wr_en    : in  std_logic;
    wr_addr  : in  unsigned(6 downto 0);
    wr_data  : in  std_logic_vector(7 downto 0);
    rd_addr  : in  unsigned(6 downto 0);
    held_in  : in  std_logic_vector(3 downto 0);
    d_in     : in  std_logic_vector(7 downto 0);
    q_clean  : out unsigned(7 downto 0);
    q_ram    : out std_logic_vector(7 downto 0);
    q_u_not  : out std_logic_vector(3 downto 0);
    q_u_and  : out std_logic_vector(3 downto 0);
    q_u_or   : out std_logic_vector(3 downto 0);
    q_u_xor  : out std_logic_vector(3 downto 0);
    q_held   : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_has9s1_dut is
  type ram_t is array (0 to 127) of std_logic_vector(7 downto 0);
  signal ram_r   : ram_t;                         -- starts all 'U'
  signal u_reg   : std_logic_vector(3 downto 0);  -- perpetually 'U' (never reset)
  signal cnt_r   : unsigned(7 downto 0) := (others => '0');
  signal held_r  : std_logic_vector(3 downto 0) := "ZLH-";
begin
  -- Clean partition: stays _2s even while u_reg and unwritten ram_r rows are 'U'
  p_clean: process(clk, rstn)
  begin
    if rstn = '0' then
      cnt_r <= (others => '0');
    elsif rising_edge(clk) then
      if en_clean = '1' then
        cnt_r <= cnt_r + 1;
      end if;
    end if;
  end process;
  q_clean <= cnt_r;

  -- Unwritten RAM stays 'U'; written rows read back cleanly in _2s
  p_ram: process(clk)
  begin
    if rising_edge(clk) then
      if wr_en = '1' then
        ram_r(to_integer(wr_addr)) <= wr_data;
      end if;
    end if;
  end process;
  q_ram <= ram_r(to_integer(rd_addr));

  -- UX01 combinational partition over perpetually-'U' FF
  q_u_not <= not u_reg;
  q_u_and <= u_reg and d_in(3 downto 0);
  q_u_or  <= u_reg or d_in(3 downto 0);
  q_u_xor <= u_reg xor d_in(3 downto 0);

  -- Tier-B held register ('Z','L','H','-') initialized via 9-state literal and
  -- overwritten cleanly (self-heals to 2s without demotion).
  p_held: process(clk)
  begin
    if rising_edge(clk) then
      held_r <= d_in(3 downto 0);
    end if;
  end process;
  q_held <= held_r;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_has9s1_tb is
end entity;

architecture tb of vhdl_svcore_has9s1_tb is
  signal clk      : std_logic := '0';
  signal rstn     : std_logic := '0';
  signal en_clean : std_logic := '1';
  signal wr_en    : std_logic := '0';
  signal wr_addr  : unsigned(6 downto 0) := (others => '0');
  signal wr_data  : std_logic_vector(7 downto 0) := (others => '0');
  signal rd_addr  : unsigned(6 downto 0) := (others => '0');
  signal held_in  : std_logic_vector(3 downto 0) := "ZLH-";
  signal d_in     : std_logic_vector(7 downto 0) := x"0C";
  signal q_clean  : unsigned(7 downto 0);
  signal q_ram    : std_logic_vector(7 downto 0);
  signal q_u_not  : std_logic_vector(3 downto 0);
  signal q_u_and  : std_logic_vector(3 downto 0);
  signal q_u_or   : std_logic_vector(3 downto 0);
  signal q_u_xor  : std_logic_vector(3 downto 0);
  signal q_held   : std_logic_vector(3 downto 0);
  signal done     : boolean := false;

  function fmt(v : std_logic_vector) return string is
    variable s : string(1 to v'length);
  begin
    for i in 0 to v'length - 1 loop
      case v(v'left - i) is
        when 'U' => s(i + 1) := 'U';
        when 'X' => s(i + 1) := 'X';
        when '0' => s(i + 1) := '0';
        when '1' => s(i + 1) := '1';
        when 'Z' => s(i + 1) := 'Z';
        when 'W' => s(i + 1) := 'W';
        when 'L' => s(i + 1) := 'L';
        when 'H' => s(i + 1) := 'H';
        when '-' => s(i + 1) := '-';
      end case;
    end loop;
    return s;
  end function;
begin
  clk <= not clk after 5 ns when not done else '0';

  u_dut: entity work.vhdl_svcore_has9s1_dut
    port map (
      clk => clk, rstn => rstn, en_clean => en_clean,
      wr_en => wr_en, wr_addr => wr_addr, wr_data => wr_data,
      rd_addr => rd_addr, held_in => held_in,
      d_in => d_in, q_clean => q_clean, q_ram => q_ram,
      q_u_not => q_u_not, q_u_and => q_u_and, q_u_or => q_u_or,
      q_u_xor => q_u_xor, q_held => q_held
    );

  p_stim: process
  begin
    -- Hold reset for 2 cycles
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    wait until falling_edge(clk);
    rstn <= '1';

    -- Write row 0..3 cleanly, leave row 64 unwritten ('U')
    for i in 0 to 3 loop
      wr_en   <= '1';
      wr_addr <= to_unsigned(i, 7);
      wr_data <= std_logic_vector(to_unsigned(16#A0# + i, 8));
      wait until falling_edge(clk);
    end loop;
    wr_en <= '0';

    -- Read written row 2 (clean) and unwritten row 64 ('U'); held_in still 'ZLH-'
    rd_addr <= to_unsigned(2, 7);
    d_in    <= x"05";  -- "0101"
    wait until falling_edge(clk);
    report "W2 cnt=" & integer'image(to_integer(q_clean))
      & " ram=" & fmt(q_ram)
      & " not=" & fmt(q_u_not)
      & " and=" & fmt(q_u_and)
      & " or=" & fmt(q_u_or)
      & " xor=" & fmt(q_u_xor)
      & " held=" & fmt(q_held);

    rd_addr <= to_unsigned(64, 7);
    d_in    <= x"0A";  -- "1010"
    wait until falling_edge(clk);
    report "U64 cnt=" & integer'image(to_integer(q_clean))
      & " ram=" & fmt(q_ram)
      & " not=" & fmt(q_u_not)
      & " and=" & fmt(q_u_and)
      & " or=" & fmt(q_u_or)
      & " xor=" & fmt(q_u_xor)
      & " held=" & fmt(q_held);

    -- Cleanly drive held_in and d_in -> self-heal to 2s
    held_in <= "1001";
    d_in    <= x"09";
    wait until falling_edge(clk);
    report "HEALED held=" & fmt(q_held);

    done <= true;
    report "DONE";
    wait;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_has9s1_demote_dut is
  port (
    clk      : in  std_logic;
    held_en  : in  std_logic;
    held_sel : in  std_logic;
    d_in     : in  std_logic_vector(3 downto 0);
    q_held   : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_has9s1_demote_dut is
  signal held_r : std_logic_vector(3 downto 0) := "ZLH-";
begin
  p_held: process(clk)
  begin
    if rising_edge(clk) then
      if held_en = '1' then
        held_r <= d_in;
      end if;
    end if;
  end process;
  q_held <= held_r when held_sel = '1' else "0000";
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_svcore_has9s1_demote_tb is
end entity;

architecture tb of vhdl_svcore_has9s1_demote_tb is
  signal clk      : std_logic := '0';
  signal held_en  : std_logic := '0';
  signal held_sel : std_logic := '0';
  signal d_in     : std_logic_vector(3 downto 0) := "1001";
  signal q_held   : std_logic_vector(3 downto 0);
  signal done     : boolean := false;

  function fmt(v : std_logic_vector) return string is
    variable s : string(1 to v'length);
  begin
    for i in 0 to v'length - 1 loop
      case v(v'left - i) is
        when 'U' => s(i + 1) := 'U';
        when 'X' => s(i + 1) := 'X';
        when '0' => s(i + 1) := '0';
        when '1' => s(i + 1) := '1';
        when 'Z' => s(i + 1) := 'Z';
        when 'W' => s(i + 1) := 'W';
        when 'L' => s(i + 1) := 'L';
        when 'H' => s(i + 1) := 'H';
        when '-' => s(i + 1) := '-';
      end case;
    end loop;
    return s;
  end function;
begin
  clk <= not clk after 5 ns when not done else '0';

  u_dut: entity work.vhdl_svcore_has9s1_demote_dut
    port map (
      clk => clk, held_en => held_en, held_sel => held_sel,
      d_in => d_in, q_held => q_held
    );

  p_stim: process
  begin
    wait until rising_edge(clk);
    wait until falling_edge(clk);
    report "MASKED held=" & fmt(q_held);
    held_sel <= '1';
    wait until falling_edge(clk);
    report "EXACT held=" & fmt(q_held);
    held_en <= '1';
    wait until falling_edge(clk);
    held_en <= '0';
    wait until falling_edge(clk);
    report "OVERW held=" & fmt(q_held);
    done <= true;
    wait;
  end process;
end architecture;
