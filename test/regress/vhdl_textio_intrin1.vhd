entity vhdl_textio_intrin1 is
end entity;

library std;
use std.textio.all;

library nvc;
use nvc.text_util.all;

architecture test of vhdl_textio_intrin1 is
    procedure check_str(got, exp : string; msg : string) is
    begin
        assert got'left = 1 and got'right = exp'length and got = exp
            report msg & ": got '" & got & "' ("
                   & integer'image(got'left) & " to "
                   & integer'image(got'right) & "), expected '" & exp & "'"
            severity failure;
    end procedure;
begin
    process
        variable l      : line;
        constant rev_s  : string(7 downto 4) := "WXYZ";
        constant off_s  : string(5 to 8) := "abcd";
        variable empty  : string(3 to 2) := "";
    begin
        -- INT_TO_STRING edge cases and bounds
        check_str(int_to_string(t_int64(integer'low)), "-2147483648", "int low");
        check_str(int_to_string(t_int64'low),
                  "-9223372036854775808", "i64 min");
        check_str(int_to_string(-100), "-100", "neg 100");
        check_str(int_to_string(-99), "-99", "neg 99");
        check_str(int_to_string(-10), "-10", "neg 10");
        check_str(int_to_string(-1), "-1", "neg 1");
        check_str(int_to_string(0), "0", "zero");
        check_str(int_to_string(1), "1", "one");
        check_str(int_to_string(9), "9", "nine");
        check_str(int_to_string(10), "10", "ten");
        check_str(int_to_string(42), "42", "42");
        check_str(int_to_string(99), "99", "99");
        check_str(int_to_string(100), "100", "100");
        check_str(int_to_string(123456789), "123456789", "123456789");
        check_str(int_to_string(t_int64(integer'high)), "2147483647", "int high");
        check_str(int_to_string(t_int64'high),
                  "9223372036854775807", "i64 max");

        -- WRITE on null line with empty string and field=0
        l := null;
        write(l, empty, right, 0);
        assert l /= null and l'length = 0
            report "null+empty+0 failed" severity failure;
        deallocate(l);

        -- WRITE on null line with empty string and field>0
        write(l, string'(""), left, 5);
        assert l /= null and l'left = 1 and l'right = 5 and l.all = "     "
            report "null+empty+5 failed" severity failure;
        deallocate(l);

        -- WRITE on null line with RIGHT/LEFT justification and padding
        write(l, string'("hi"), right, 5);
        assert l.all = "   hi" and l'left = 1 and l'right = 5
            report "null right pad failed" severity failure;
        write(l, string'("ok"), left, 4);
        assert l.all = "   hiok  " and l'left = 1 and l'right = 9
            report "append left pad failed" severity failure;
        write(l, string'("TOOLONG"), left, 3);
        assert l.all = "   hiok  TOOLONG" and l'left = 1 and l'right = 16
            report "append field < len failed" severity failure;

        -- WRITE empty string with field=0 on non-empty line leaves line intact
        write(l, empty, left, 0);
        assert l.all = "   hiok  TOOLONG" and l'left = 1 and l'right = 16
            report "non-empty+empty+0 failed" severity failure;

        -- WRITE with reversed and non-1-based slices
        deallocate(l);
        write(l, rev_s, left, 6);
        assert l.all = "WXYZ  " and l'left = 1 and l'right = 6
            report "rev slice left failed" severity failure;
        write(l, off_s, right, 6);
        assert l.all = "WXYZ    abcd" and l'left = 1 and l'right = 12
            report "off slice right failed" severity failure;

        -- WRITE with aliasing (write(l, l.all))
        deallocate(l);
        write(l, string'("AB"), right, 0);
        write(l, l.all, left, 4);
        assert l.all = "ABAB  " and l'left = 1 and l'right = 6
            report "alias write failed" severity failure;

        -- WRITE on descending line
        deallocate(l);
        l := new string(5 downto 2);
        l.all := "PQRS";
        write(l, string'("!"), right, 3);
        assert l.all = "PQRS  !" and l'left = 1 and l'right = 7
            report "descending line failed" severity failure;

        -- WRITE across field=0..20
        for f in 0 to 20 loop
            deallocate(l);
            write(l, string'("xy"), right, f);
            if f <= 2 then
                assert l.all = "xy" and l'length = 2
                    report "right sweep small failed" severity failure;
            else
                assert l'length = f and l(f - 1 to f) = "xy"
                    report "right sweep pad failed" severity failure;
                for k in 1 to f - 2 loop
                    assert l(k) = ' '
                        report "right sweep space failed" severity failure;
                end loop;
            end if;

            deallocate(l);
            write(l, string'("xy"), left, f);
            if f <= 2 then
                assert l.all = "xy" and l'length = 2
                    report "left sweep small failed" severity failure;
            else
                assert l'length = f and l(1 to 2) = "xy"
                    report "left sweep pad failed" severity failure;
                for k in 3 to f loop
                    assert l(k) = ' '
                        report "left sweep space failed" severity failure;
                end loop;
            end if;
        end loop;

        deallocate(l);
        report "PASS";
        wait;
    end process;
end architecture;
