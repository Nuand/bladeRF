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

entity headless_tb is
    generic (INJECT_FAULT : boolean := false);
end entity;

architecture test of headless_tb is
    signal passed : boolean := false;
    signal clock : std_logic := '0';
    signal leds : std_logic_vector(3 downto 1);
    signal tx_enable, rx_enable, radio_reset : std_logic;
begin
    clock <= not clock after 13 ns;
    dut : entity work.bladerf(headless)
        port map (
            c4_clock => clock, dac_sdo => '0', led => leds,
            lms_rx_clock_out => '0', lms_rx_data => (others => '0'),
            lms_rx_iq_select => '0', lms_rx_enable => rx_enable,
            lms_tx_enable => tx_enable, c4_tx_clock => '0',
            lms_pll_out => '0', lms_reset => radio_reset,
            si_scl => open, si_sda => open, fx3_pclk => '0',
            fx3_gpif => open, fx3_ctl => open, fx3_uart_txd => '1',
            ref_vctcxo_tune => '0', ref_sma_clock => '0', mini_exp1 => open,
            mini_exp2 => open, exp_present => '0', exp_spi_miso => '0',
            exp_clock_in => '0', exp_gpio => open
        );

    process
        alias data is << signal dut.read_data : std_logic_vector(15 downto 0) >>;
    begin
        wait for 1 ns;
        assert leds = "110" and (tx_enable or rx_enable or radio_reset) = '0'
            report "startup state or radio controls incorrect" severity failure;
        wait for 30 us;
        assert leds = "110" report "self-test skipped the inverted pattern" severity failure;
        if INJECT_FAULT then
            data <= force x"dead";
            wait for 100 ns;
            data <= release;
        end if;
        wait for 20 us;
        if INJECT_FAULT then
            assert leds = "011" report "RAM fault went undetected" severity failure;
        else
            assert leds = "101" report "RAM self-test failed" severity failure;
        end if;
        assert (tx_enable or rx_enable or radio_reset) = '0'
            report "self-test enabled the radio" severity failure;
        report "Headless LED and RF checks passed";
        passed <= true;
        wait;
    end process;
end architecture;
