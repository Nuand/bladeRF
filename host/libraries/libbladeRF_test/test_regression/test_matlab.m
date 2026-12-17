%
% Copyright (c) 2026 Nuand LLC
%
% Permission is hereby granted, free of charge, to any person obtaining a copy
% of this software and associated documentation files (the "Software"), to deal
% in the Software without restriction, including without limitation the rights
% to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
% copies of the Software, and to permit persons to whom the Software is
% furnished to do so, subject to the following conditions:
%
% The above copyright notice and this permission notice shall be included in
% all copies or substantial portions of the Software.
%
% THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
% IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
% FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
% AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
% LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
% OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
% THE SOFTWARE.
%

% Run in an isolated Octave process with the MATLAB library API simulated.
1;

function arch = computer(~)
    arch = 'glnxa64';
end

function value = struct(varargin)
    if nargin == 1 && isequal(varargin{1}, '')
        varargin = {};
    end
    value = builtin('struct', varargin{:});
end

function access = immutable()
    access = 'private';
end

function loaded = libisloaded(~)
    global missing
    loaded = isempty(missing);
end

function [notfound, warnings] = loadlibrary(lib, proto)
    global missing
    assert(lib, 'libbladeRF');
    assert(func2str(proto), 'libbladeRF_proto');
    notfound = missing;
    warnings = '';
end

function s = libstruct(name)
    s = struct();
    if strcmp(name, 'bladerf_range')
        s = struct('min', 1, 'max', 3e9);
    end
end

function ptr = libpointer(name, value = [])
    global rx_metadata native_version
    if strcmp(name, 'bladerf_metadata') && ~isempty(rx_metadata)
        value = rx_metadata;
    elseif strcmp(name, 'bladerf_version')
        value = native_version;
    end
    ptr = struct('value', value, 'Value', value);
end

function varargout = calllib(~, name, varargin)
    global calls reject_enable
    calls{end+1} = [{name}, varargin(2:end)];
    varargout = num2cell(zeros(1, nargout));
    switch name
        case 'bladerf_sync_rx'
            varargout{3} = varargin{2};
        case 'bladerf_enable_module'
            if reject_enable && varargin{3}
                varargout{1} = -3;
            end
        case 'bladerf_strerror'
            varargout{1} = 'Invalid parameter';
        case 'bladerf_is_fpga_configured'
            varargout{1} = 1;
        case 'bladerf_get_devinfo'
            varargout{3} = struct('serial', '', 'backend', 'BLADERF_BACKEND_LIBUSB');
        case 'bladerf_get_fpga_size'
            varargout{3} = 'BLADERF_FPGA_A9';
        case 'bladerf_get_gain_mode'
            varargout{3} = 'BLADERF_GAIN_MGC';
        case 'bladerf_get_rx_mux'
            varargout{3} = 'BLADERF_RX_MUX_BASEBAND';
        case 'bladerf_get_timestamp'
            varargout{3} = numel(calls) * 2^21;
        case 'bladerf_device_speed'
            varargout{1} = 'BLADERF_DEVICE_SPEED_SUPER';
    end
end

[~, ~, enums] = libbladeRF_proto();
fmt = enums.bladerf_format;
expected = str2double(argv());
assert(fmt.BLADERF_FORMAT_SC16_Q11_META, expected(3));
assert([fmt.BLADERF_FORMAT_SC16_Q11; fmt.BLADERF_FORMAT_SC16_Q11_PACKED;
        fmt.BLADERF_FORMAT_SC16_Q11_META; fmt.BLADERF_FORMAT_PACKET_META;
        fmt.BLADERF_FORMAT_SC8_Q7; fmt.BLADERF_FORMAT_SC8_Q7_META], expected);

global calls reject_enable missing rx_metadata native_version
calls = {};
reject_enable = false;
missing = {'bladerf_open'};
fail("bladeRF.log_level('info')", 'Failed to find functions');
missing = {'bladerf_update_quick_tune', 'bladerf_open'};
fail("bladeRF.log_level('info')", 'Failed to find functions');
missing = {'bladerf_update_quick_tune'};
native_version = struct('major', 2, 'minor', 6, 'patch', 1, 'describe', '2.6.1');
b = bladeRF();
missing = {};
b.rx.start();
for n = [8 6]
    rx_metadata = struct('actual_count', n, 'status', uint32(1), ...
                         'timestamp', uint64(123456));
    [~, ~, count, overrun] = b.receive(8);
    assert(count, n);
    assert(overrun, n < 8);
end
rx_metadata = [];
b.rx.stop();
delete(b);

native_version = struct('major', 2, 'minor', 7, 'patch', 0, 'describe', '2.7.0');
b = bladeRF();
b.tx.start();
b.transmit([1; 1i], 2, 0, true, true);
assert(calls{end}{1}, 'bladerf_sync_tx');
assert(calls{end}{4}.value.flags, 7);
assert(calls{end}{5}, 2);
b.transmit(0, 0, 8192, true, false);
assert(calls{end}{4}.value.flags, 1);
assert(calls{end}{5}, 0);
b.transmit(0, 0, 8200, false, true);
assert(calls{end}{4}.value.flags, 10);
b.transmit(0);
assert(calls{end}{5}, 2 * b.tx.config.timeout_ms);
b.transmit(0, 0, 0, false, true);
b.tx.stop();

for port = [2, 1]
    b.tx.channel = sprintf('TX%d', port);
    b.rx.channel = sprintf('RX%d', port);
    tx = 2 * port - 1;
    rx = tx - 1;
    b.tx.gain = -10;
    assert(calls{end}, {'bladerf_set_gain', tx, -10});
    gain = b.tx.gain;
    assert(calls{end}(1:2), {'bladerf_get_gain', tx});
    b.rx.agc = 'manual';
    assert(calls{end}, {'bladerf_set_gain_mode', rx, 'BLADERF_GAIN_MGC'});
    assert(b.rx.agc, 'manual');
    assert(calls{end}(1:2), {'bladerf_get_gain_mode', rx});
    b.rx.gain = 20;
    assert(calls{end}, {'bladerf_set_gain', rx, 20});
    gain = b.rx.gain;
    assert(calls{end}(1:2), {'bladerf_get_gain', rx});
end

b.rx.start();
b.rx.channel = 'RX2';
assert(calls{end-2}, {'bladerf_enable_module', 0, false});
assert(calls{end-1}(1:3), {'bladerf_sync_config', 0, 'BLADERF_FORMAT_SC16_Q11_META'});
assert(calls{end}, {'bladerf_enable_module', 2, true});
b.rx.agc = 'manual';
assert(calls{end}, {'bladerf_set_gain_mode', 2, 'BLADERF_GAIN_MGC'});

reject_enable = true;
fail("b.rx.channel = 'RX1'", 'bladerf_enable_module');
assert(~b.rx.running);
b.rx.config.timeout_ms = 200;
reject_enable = false;
b.rx.start();
assert(calls{end}, {'bladerf_enable_module', 0, true});
for result = [8 0 0; 8 4 0; 6 0 1; 8 1 1; 8 5 1]'
    rx_metadata = struct('actual_count', result(1), 'status', uint32(result(2)), ...
                         'timestamp', uint64(123456));
    [~, timestamp, count, overrun] = b.receive(8);
    assert(count, result(1));
    assert(overrun, logical(result(3)));
end
assert(timestamp, rx_metadata.timestamp);
rx_metadata = [];
b.rx.stop();
fail("b.rx.channel = 'TX2'", 'Invalid RX channel');
fail("b.tx.channel = 'RX2'", 'Invalid TX channel');

b.rx.mux = b.rx.mux;
assert(calls{end}, {'bladerf_set_rx_mux', 'BLADERF_RX_MUX_BASEBAND'});
b.rx.mux = 'baseband_lms';
assert(calls{end}, {'bladerf_set_rx_mux', 'BLADERF_RX_MUX_BASEBAND_LMS'});
fail("b.rx.mux = 'invalid'", 'Invalid RX mux mode');
delete(b);

% Ignore property display in the example. Octave reads every dependent
% property, including RX-only controls on the TX object.
function disp(~)
end

addpath(fullfile(fileparts(which('libbladeRF_proto')), 'test'));
calls = {};
bladeRF_tx_tone('single burst', 915e6, 3e6, 1.5e6, 10e3, 1);
bladeRF_tx_tone('split burst', 915e6, 3e6, 1.5e6, 10e3, 1);
tx = calls(cellfun(@(call) strcmp(call{1}, 'bladerf_sync_tx'), calls));
assert(cellfun(@(call) call{5}, tx), [2000, 1000, 1000, 1000]);
