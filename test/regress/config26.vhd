-- Selected component names in component specifications and block
-- configurations (IEEE 1076-1993 section 5.2 / 2008 section 7.3),
-- including package visibility from a generate declarative part.

package config26_pkg is
    component leaf_comp is
        generic (
            val : integer := 0
        );
        port (
            q : out integer
        );
    end component;
end package;

entity config26_leaf is
    generic (
        val : integer := 0
    );
    port (
        q : out integer
    );
end entity;

architecture rtl of config26_leaf is
begin
    q <= val;
end architecture;

entity config26_top is
    generic (
        enable_gen : boolean := true
    );
end entity;

architecture struct of config26_top is
    signal q1, q2, q3 : integer := -1;
begin
    g : if enable_gen generate
        use work.config26_pkg;
    begin
        u1 : component config26_pkg.leaf_comp
            port map (q => q1);

        u2 : component config26_pkg.leaf_comp
            port map (q => q2);
    end generate;

    g2 : if enable_gen generate
        use work.config26_pkg.all;
    begin
        u3 : leaf_comp
            port map (q => q3);
    end generate;

    process is
    begin
        wait for 1 ns;
        assert q1 = 17 report "expected q1=17, got " & integer'image(q1)
            severity failure;
        assert q2 = 42 report "expected q2=42, got " & integer'image(q2)
            severity failure;
        assert q3 = 99 report "expected q3=99, got " & integer'image(q3)
            severity failure;
        wait;
    end process;
end architecture;

configuration config26 of config26_top is
    for struct
        for g
            for u1 : config26_pkg.leaf_comp
                use entity work.config26_leaf(rtl)
                    generic map (val => 17);
            end for;
            for others : config26_pkg.leaf_comp
                use entity work.config26_leaf(rtl)
                    generic map (val => 42);
            end for;
        end for;
        for g2
            for all : work.config26_pkg.leaf_comp
                use entity work.config26_leaf(rtl)
                    generic map (val => 99);
            end for;
        end for;
    end for;
end configuration;
