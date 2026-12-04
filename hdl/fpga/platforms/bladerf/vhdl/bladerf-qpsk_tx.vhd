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
use work.constellation_mapper_p.all;

architecture qpsk_tx of classic_modem is
    signal mapped : constellation_mapper_outputs_t;
begin
    mapper : entity work.constellation_mapper
        generic map (SCALE_FACTOR => 2047.0, MODULATIONS => (0 => PSK_4))
        port map (
            clock => tx_clock,
            inputs => (std_logic_vector(host_tx.data_i), PSK_4, host_tx.data_v and not tx_reset),
            outputs => mapped
        );
    radio_tx <= (mapped.symbol.re, mapped.symbol.im, mapped.valid);
    host_rx <= radio_rx;
end architecture;
