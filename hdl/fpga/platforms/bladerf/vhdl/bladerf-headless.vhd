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

architecture headless of bladerf is
    type phase_t is (writing, reading, checking, passed, failed);
    type state_t is record
        phase   : phase_t;
        address : unsigned(7 downto 0);
        invert  : boolean;
    end record;
    signal current, future : state_t := (writing, (others => '0'), false);
    type ram_t is array (0 to 255) of std_logic_vector(15 downto 0);
    signal ram : ram_t;
    signal pattern, read_data : std_logic_vector(15 downto 0);
begin
    pattern <= std_logic_vector(not current.address & current.address) when current.invert
          else std_logic_vector(current.address & not current.address);

    process(c4_clock)
    begin
        if rising_edge(c4_clock) then
            current <= future;
            if current.phase = writing then
                ram(to_integer(current.address)) <= pattern;
            end if;
            read_data <= ram(to_integer(current.address));
        end if;
    end process;

    process(all)
    begin
        future <= current;
        case current.phase is
            when writing =>
                future.address <= current.address + 1;
                if current.address = x"ff" then
                    future.phase <= reading;
                end if;
            when reading =>
                future.phase <= checking;
            when checking =>
                future.address <= current.address + 1;
                future.phase <= reading;
                if read_data /= pattern then
                    future.phase <= failed;
                elsif current.address = x"ff" then
                    if current.invert then
                        future.phase <= passed;
                    else
                        future.invert <= true;
                        future.phase <= writing;
                    end if;
                end if;
            when passed | failed => null;
        end case;
    end process;

    with current.phase select led <=
        "101" when passed, "011" when failed, "110" when others;
    lms_rx_enable <= '0';
    lms_tx_enable <= '0';
    lms_reset <= '0';
    lms_tx_data <= (others => '0');
    lms_tx_iq_select <= '0';
    lms_rx_v <= (others => '0');
    lms_tx_v <= (others => '0');
    lms_sclk <= '0';
    lms_sdio <= '0';
    lms_sen <= '1';
    dac_sclk <= '0';
    dac_sdi <= '0';
    dac_csx <= '1';
    si_scl <= 'Z';
    si_sda <= 'Z';
    fx3_gpif <= (others => 'Z');
    fx3_ctl <= (others => 'Z');
    fx3_uart_rxd <= '1';
    fx3_uart_cts <= 'Z';
    mini_exp1 <= 'Z';
    mini_exp2 <= 'Z';
    exp_gpio <= (others => 'Z');
    exp_spi_clock <= '0';
    exp_spi_mosi <= '0';
end architecture;
