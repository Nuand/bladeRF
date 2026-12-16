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

[~, ~, enums] = libbladeRF_proto();
fmt = enums.bladerf_format;
expected = str2double(argv());
assert(fmt.BLADERF_FORMAT_SC16_Q11_META, expected(3));
assert([fmt.BLADERF_FORMAT_SC16_Q11; fmt.BLADERF_FORMAT_SC16_Q11_PACKED;
        fmt.BLADERF_FORMAT_SC16_Q11_META; fmt.BLADERF_FORMAT_PACKET_META;
        fmt.BLADERF_FORMAT_SC8_Q7; fmt.BLADERF_FORMAT_SC8_Q7_META], expected);
