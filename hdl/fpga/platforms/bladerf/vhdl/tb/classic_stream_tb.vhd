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

entity classic_stream_tb is
    generic (FSK : boolean := false);
end entity;

architecture test of classic_stream_tb is
    signal passed : boolean := false;
    signal c4, pclk, sample_clock : std_logic := '0';
    signal ctl : std_logic_vector(12 downto 0);
    signal gpif : std_logic_vector(31 downto 0);
    signal sample_data : signed(11 downto 0);
    signal iq_select : std_logic;
begin
    c4 <= not c4 after 13.021 ns;
    pclk <= not pclk after 5 ns;
    sample_clock <= not sample_clock after 15.625 ns;
    dut : entity work.bladerf(hosted_bladerf)
        generic map (USE_MODEM => true)
        port map (
            c4_clock => c4, dac_sdo => '0', lms_rx_clock_out => sample_clock,
            lms_rx_data => sample_data, lms_rx_iq_select => not iq_select,
            c4_tx_clock => sample_clock, lms_tx_data => sample_data,
            lms_tx_iq_select => iq_select, lms_pll_out => c4,
            si_scl => open, si_sda => open, fx3_pclk => pclk, fx3_gpif => gpif,
            fx3_ctl => ctl, fx3_uart_txd => '1', ref_vctcxo_tune => '0',
            ref_sma_clock => '0', mini_exp1 => open, mini_exp2 => open,
            exp_present => '0', exp_spi_miso => '0', exp_clock_in => '0', exp_gpio => open
        );

    process
        alias gpio is << signal dut.nios_gpo_slv : std_logic_vector(31 downto 0) >>;
        alias received is << signal dut.rx_samples : sample_streams_t(0 to 0) >>;
        type levels_t is array (0 to 3) of integer;
        constant re : levels_t := (1447, -1447, 1447, -1447);
        constant im : levels_t := (1447, 1447, -1447, -1447);
        variable i, q, prev_i, prev_q, direction, matches : integer;
    begin
        gpio <= force x"00000007";
        for symbol in 0 to 3 loop
            ctl <= (7 | 6 | 8 | 12 => '1', 4 | 5 | 10 | 11 => '0', others => 'Z');
            gpif <= x"0555" & std_logic_vector(to_unsigned(symbol, 16));
            wait for 2 us;
            ctl(7) <= '0';
            wait for 2 us;
            ctl(5) <= '1';
            ctl(4) <= '1';
            matches := 0;
            prev_i := 0;
            prev_q := 0;
            i := 0;
            for tick in 1 to 512 loop
                wait until falling_edge(sample_clock);
                if iq_select = '0' then
                    i := to_integer(sample_data);
                else
                    q := to_integer(sample_data);
                    direction := prev_i * q - prev_q * i;
                    if (FSK and ((symbol mod 2 = 0 and direction > 0)
                              or (symbol mod 2 = 1 and direction < 0)))
                        or (not FSK and i = re(symbol) and q = im(symbol)) then
                        matches := matches + 1;
                    else
                        matches := 0;
                    end if;
                    prev_i := i;
                    prev_q := q;
                    exit when matches = 8;
                end if;
            end loop;
            assert matches = 8 report "USB word did not produce expected LMS samples for "
                & integer'image(symbol) severity failure;
            if FSK then
                wait for 8 us;
                matches := 0;
                for tick in 0 to 31 loop
                    wait until falling_edge(sample_clock);
                    if received(0).data_v = '1' then
                        assert received(0).data_i = symbol mod 2 and received(0).data_q = 0
                            report "LMS loopback delivered the wrong FSK bit" severity failure;
                        matches := matches + 1;
                    end if;
                end loop;
                assert matches = 16 report "LMS loopback lost RX samples" severity failure;
            end if;
        end loop;
        report "USB-to-LMS stream checks passed";
        passed <= true;
        wait;
    end process;
end architecture;
