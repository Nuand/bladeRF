# NIOS tuning-mode capabilities

The bladeRF2 host queries the loaded NIOS image after FPGA protocol
setup, before RFIC initialization. Support is independent of current RFIC
readiness. An advertised implementation still needs the existing version,
controller-presence and initialization checks.

## NIOS register

The register is part of the generic 16x64 packet handler, outside the optional
RFIC command target. Definitions live in `fpga_common/include/nios_pkt_16x64.h`.

| Field | Value |
| --- | --- |
| Packet | 16 bytes, 16x64 format, magic `E` (`0x45`) |
| Target | `NIOS_PKT_16x64_TARGET_CAPABILITIES` (`0x02`) |
| Address | `NIOS_PKT_16x64_CAP_QUERY_TUNING_MODES` (`0x0000`) |
| Access | Read only; request data and reserved fields zero |
| Reply data bit 0 | `BLADE_TUNING_MODE_HOST` |
| Reply data bit 1 | `BLADE_TUNING_MODE_FPGA` |
| Reply data bits 63:2 | Reserved; device sends zero, host ignores unknown bits |

Packet address and data fields are little-endian. For example, HOST=1/FPGA=1
returns data `0x0000000000000003`. The complete request and reply are:

```text
request: 45 02 00 00 00 00 00 00 00 00 00 00 00 00 00 00
reply:   45 02 02 00 00 00 03 00 00 00 00 00 00 00 00 00
```

On bladeRF2, the NIOS build always advertises HOST support. It additionally
advertises FPGA support when `BLADERF_NIOS_LIBAD936X` is enabled. Neither path
accesses or initializes the RFIC to answer the query. Writes and undefined
capability addresses are rejected. Both modes may be supported, but only one
controller is active at a time.

| HOST | FPGA | Default / permitted selections |
| --- | --- | --- |
| 0 | 0 | Invalid configuration; RF initialization fails with UNSUPPORTED |
| 1 | 0 | HOST only |
| 0 | 1 | FPGA only |
| 1 | 1 | HOST default; either mode may be selected |

## Lifecycle and compatibility

A configured stream blocks FPGA replacement and tuning-mode changes. A rejected
transfer count or unsupported sync format preserves the existing stream and its
sample format.

Before FPGA replacement, the host asks the old image to release its RFIC
controller. If that request times out, the host discards the old PHY context
and proceeds through the FX3 programming interface. A device disconnect stops
the operation. Other cleanup errors return to the caller before programming.
The host invalidates tuning permissions before programming and queries them
again during initialization of the new image. Failed loads and failed queries
leave permissions unknown. A device opened without a loaded FPGA remains
available for maintenance. Host RF control requires permission from the loaded
image or the recognized legacy fallback.

Only an exact, matching failure response with zero data is recognized as the
legacy unknown-target rejection. This immutable metadata read has no RFIC
operation that can fail. The host validates the full packet identity, direction,
address, flags and reserved bytes before considering that rejection. A successful
reply is the supported-mode bitmask. A successful zero mask advertises no usable
tuning mode and RF initialization fails with UNSUPPORTED; it does not enable
legacy fallback. Short transfers, malformed packets, timeouts, endpoint stalls
and driver errors remain errors. A failure reply with nonzero data remains an
operation error. The packet's old failure convention cannot identify the cause
beyond that exact legacy rejection; it is not a general
unsupported-command rule for other NIOS operations.

Recognized legacy NIOS images retain the previous tuning policy. Discovery uses
the register reply rather than a version threshold. Old hosts do not issue it
and keep their previous behavior. Both USB backend tables use the NIOS operation.
Libusb and CyAPI use their existing bulk transfer length/error checks.

For an advertised set, `BLADERF_DEFAULT_TUNING_MODE=host|fpga` and
`bladerf_set_tuning_mode()` reject an unsupported selection. The other RFIC
controller is consulted/released only when permitted. Initialization failures
propagate without falling back to a forbidden controller. Unknown environment
values are ignored. The public API/ABI is unchanged; `bladerf_get_tuning_mode()`
and CLI `print tuning_mode` still report the active mode.

## Tests

The POSIX/libusb regression suite includes `libbladeRF.tuning_capabilities`
in `make test_all`. To run its three fixtures independently from the repository
root:

```sh
cmake -S . -B build -DBUILD_TUNING_MODE_TESTS=ON -DBUILD_DOCUMENTATION=OFF
cmake --build build --target test_tuning_modes test_nios_tuning_host test_nios_tuning_both
ctest --test-dir build/host/libraries/libbladeRF --output-on-failure
```

The host test compiles production board and USB paths with fake RFIC controllers
and a fake libusb bulk transaction. It covers all masks, overrides, handoff,
readiness, malformed replies, transport errors, legacy rejection and FPGA-load
cleanup ordering, cleanup failure, and capability invalidation/requery. Two tests
compile the production NIOS handler with and without RFIC support; peripheral
stubs abort if discovery touches hardware.
These tests never discover or open a device. Native handler tests do not establish
a successful NIOS cross-build or FPGA image build. Physical compatibility and
Windows driver behavior need separate validation.
