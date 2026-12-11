-- Phase callbacks registered, removed and registered again while the
-- simulation runs (vhpi/vhpi40.c)

entity vhpi40 is
end entity;

architecture test of vhpi40 is
   signal clk : bit := '0';
   signal cnt : natural := 0;
begin
   clk <= not clk after 5 ns when now < 100 ns;

   process (clk) is
   begin
      if clk'event and clk = '1' then
         cnt <= cnt + 1;
      end if;
   end process;
end architecture;
