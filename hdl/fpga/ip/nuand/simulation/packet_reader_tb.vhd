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

entity packet_reader_tb is
    generic (GATED : boolean := false; FIRST_WORDS : positive := 8);
end entity;

architecture test of packet_reader_tb is
    type lengths_t is array (natural range <>) of positive;
    constant LENGTHS : lengths_t := (FIRST_WORDS, 5, 6, 1, 7);
    signal clock : std_logic := '0';
    signal reset : std_logic := '1';
    signal ready, data_read, meta_read, meta_empty : std_logic;
    signal packet : packet_control_t;
    signal data : std_logic_vector(63 downto 0);
    signal meta : std_logic_vector(127 downto 0) := (others => '0');
    signal metadata_index, data_index, pair_index, cycle : natural := 0;
    signal complete : boolean := false;
    signal waiting_for_header : boolean := true;

    function payload(frame, word_index : natural) return std_logic_vector is
    begin
        return std_logic_vector(to_unsigned(256 * (frame + 1) + word_index, 32));
    end function;
begin
    clock <= not clock after 5 ns;
    reset <= '0' after 40 ns;
    ready <= '1' when not GATED or waiting_for_header or cycle mod 7 < 3 else '0';
    meta_empty <= '1' when metadata_index = LENGTHS'length else '0';
    meta(15 downto 0) <= std_logic_vector(to_unsigned(LENGTHS(metadata_index), 16))
                         when metadata_index < LENGTHS'length else (others => '0');
    data <= payload(data_index, 2 * pair_index + 1) & payload(data_index, 2 * pair_index);

    reader : entity work.fifo_reader
        generic map (NUM_STREAMS => 2, FIFO_DATA_WIDTH => 64)
        port map (
            clock => clock, reset => reset, enable => '1', usb_speed => '0',
            meta_en => '1', packet_en => '1', eight_bit_mode_en => '0',
            highly_packed_mode_en => '0', timestamp => to_unsigned(100, 64),
            fifo_usedw => (others => '0'), fifo_read => data_read,
            fifo_empty => '0', fifo_data => data, packet_control => packet,
            packet_empty => open, packet_ready => ready,
            meta_fifo_usedw => (others => '0'), meta_fifo_read => meta_read,
            meta_fifo_empty => meta_empty, meta_fifo_data => meta,
            in_sample_controls => (others => (enable => '1', data_req => '1')),
            out_samples => open, underflow_led => open, underflow_count => open,
            underflow_duration => (others => '0'));

    check : process(clock)
        variable frame, word_index : natural := 0;
    begin
        if rising_edge(clock) and reset = '0' then
            cycle <= cycle + 1;
            if meta_read = '1' then
                metadata_index <= metadata_index + 1;
            end if;
            if data_read = '1' then
                assert data_index < LENGTHS'length report "Read past final frame" severity failure;
                if pair_index = (LENGTHS(data_index) - 1) / 2 then
                    data_index <= data_index + 1;
                    pair_index <= 0;
                else
                    pair_index <= pair_index + 1;
                end if;
            end if;
            if packet.data_valid = '1' then
                waiting_for_header <= packet.pkt_eop = '1';
                assert frame < LENGTHS'length report "Unexpected extra frame" severity failure;
                assert packet.data = payload(frame, word_index)
                    report "Wrong payload at frame " & natural'image(frame) &
                           " word " & natural'image(word_index) severity failure;
                assert (packet.pkt_sop = '1') = (word_index = 0)
                    report "Wrong start at frame " & natural'image(frame) severity failure;
                assert (packet.pkt_eop = '1') = (word_index + 1 = LENGTHS(frame))
                    report "Wrong end at frame " & natural'image(frame) &
                           " word " & natural'image(word_index) severity failure;
                if word_index + 1 = LENGTHS(frame) then
                    word_index := 0;
                    frame := frame + 1;
                    complete <= frame = LENGTHS'length;
                else
                    word_index := word_index + 1;
                end if;
            end if;
        end if;
    end process;

    watchdog : process
    begin
        wait for 4 us + FIRST_WORDS * 30 ns;
        assert complete and data_index = LENGTHS'length and metadata_index = LENGTHS'length
            report "Incomplete packet sequence" severity failure;
        report "Packet sequence passed";
        wait;
    end process;
end architecture;
