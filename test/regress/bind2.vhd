-- A recursive design can be analysed twice

entity bind2 is
    generic (n : natural := 2);
    port (x : in bit; y : out bit);
end entity;

architecture recursive of bind2 is
    signal m : bit;
begin
    g1 : if n > 0 generate
        u : entity work.bind2(recursive) generic map (n - 1) port map (x, m);
    end generate;
    g2 : if n = 0 generate
        m <= x;
    end generate;
    y <= m;
end architecture;
