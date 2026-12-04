-- Copyright (c) 2026 Nuand LLC
--
-- Permission is hereby granted, free of charge, to any person obtaining a copy
-- of this software and associated documentation files (the "Software"), to deal
-- in the Software without restriction, including without limitation the rights
-- to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
-- copies of the Software, and to permit persons to whom the Software is
-- furnished to do so, subject to the following conditions:
--
-- The above copyright notice and this permission notice shall be included in
-- all copies or substantial portions of the Software.
--
-- THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
-- IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
-- FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
-- AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
-- LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
-- OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
-- THE SOFTWARE.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.fifo_readwrite_p.all;

entity classic_modem_tb is
    generic (FSK : boolean := false);
end entity;

architecture test of classic_modem_tb is
    signal passed : boolean := false;
    signal clock : std_logic := '0';
    signal reset : std_logic := '1';
    signal host_tx, host_rx, radio_tx : sample_stream_t := ZERO_SAMPLE;
begin
    clock <= not clock after 5 ns;
    dut : entity work.classic_modem
        port map (clock, reset, host_tx, radio_tx, clock, reset, radio_tx, host_rx);

    process
        type levels_t is array (0 to 3) of integer;
        constant re : levels_t := (1447, -1447, 1447, -1447);
        constant im : levels_t := (1447, 1447, -1447, -1447);
        variable received : natural;
    begin
        wait for 40 ns;
        wait until falling_edge(clock);
        reset <= '0';
        if FSK then
            for symbol in 0 to 3 loop
                received := 0;
                host_tx.data_i <= to_signed(symbol mod 2, 16);
                for tick in 0 to 255 loop
                    host_tx.data_v <= not host_tx.data_v;
                    wait until falling_edge(clock);
                    if tick > 128 and host_rx.data_v = '1' then
                        assert host_rx.data_i = symbol mod 2 and host_rx.data_q = 0
                            report "FSK loopback decoded the wrong tone" severity failure;
                        received := received + 1;
                    end if;
                end loop;
                assert received = 64 report "FSK lost sample strobes" severity failure;
            end loop;
        else
            host_tx.data_q <= x"5555";
            for symbol in 0 to 3 loop
                host_tx.data_i <= to_signed(16#10# + symbol, 16);
                host_tx.data_v <= '1';
                wait until falling_edge(clock);
                assert radio_tx.data_i = re(symbol) and radio_tx.data_q = im(symbol)
                    and radio_tx.data_v = '1' report "incorrect QPSK symbol" severity failure;
                assert host_rx = radio_tx report "QPSK receive passthrough failed" severity failure;
            end loop;
            host_tx.data_v <= '0';
            wait until falling_edge(clock);
            assert radio_tx.data_v = '0' report "QPSK emitted a spurious symbol" severity failure;
        end if;
        report "Classic modem stream checks passed";
        passed <= true;
        wait;
    end process;
end architecture;
