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
    loaded = true;
end

function s = libstruct(name)
    s = struct();
    if strcmp(name, 'bladerf_range')
        s = struct('min', 1, 'max', 3e9);
    end
end

function ptr = libpointer(~, value = [])
    ptr = struct('value', value, 'Value', value);
end

function varargout = calllib(~, name, varargin)
    global calls
    calls{end+1} = [{name}, varargin(2:end)];
    varargout = num2cell(zeros(1, nargout));
    switch name
        case 'bladerf_is_fpga_configured'
            varargout{1} = 1;
        case 'bladerf_get_devinfo'
            varargout{3} = struct('serial', '', 'backend', 'BLADERF_BACKEND_LIBUSB');
        case 'bladerf_get_fpga_size'
            varargout{3} = 'BLADERF_FPGA_A9';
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

global calls
calls = {};
b = bladeRF();
b.tx.start();
b.transmit([1; 1i], 2, 0, true, true);
assert(calls{end}{1}, 'bladerf_sync_tx');
assert(calls{end}{4}.value.flags, 7);
b.transmit(0, 0, 8192, true, false);
assert(calls{end}{4}.value.flags, 1);
b.transmit(0, 0, 8200, false, true);
assert(calls{end}{4}.value.flags, 10);
b.tx.stop();
delete(b);
