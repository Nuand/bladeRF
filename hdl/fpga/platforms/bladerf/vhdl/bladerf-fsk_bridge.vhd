-- Copyright (c) 2013 Nuand LLC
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

architecture fsk_bridge of classic_modem is
    signal decision : signed(15 downto 0);
begin
    modulator : entity work.fsk_modulator
        port map (
            clock => tx_clock, reset => tx_reset, symbol => host_tx.data_i(0),
            symbol_valid => host_tx.data_v, sample_enable => host_tx.data_v,
            out_real => radio_tx.data_i, out_imag => radio_tx.data_q,
            out_valid => radio_tx.data_v
        );
    demodulator : entity work.fsk_demodulator
        port map (
            clock => rx_clock, reset => rx_reset, in_real => radio_rx.data_i,
            in_imag => radio_rx.data_q, in_valid => radio_rx.data_v,
            out_ssd => decision, out_valid => host_rx.data_v
        );
    host_rx.data_i <= (0 => decision(decision'high), others => '0');
    host_rx.data_q <= (others => '0');
end architecture;
