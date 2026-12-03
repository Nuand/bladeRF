Fox Hunt Demo Application
=========================

The bladeRF 2.0 micro xA4, xA5 and xA9 foxhunt images transmit Morse code without
a host. Loading the image starts the beacon on TX1. The default message is
`PARIS PARIS` at 5 WPM on 915 MHz. The TX bias tee is on while transmitting.

At 5 WPM a dot lasts 240 ms. The 1.536 MHz tone generator represents the
requested 1 kHz tone as 937.5 Hz. Each message has one second of silence at
either end, followed by ten seconds with TX and the bias tee off. Edit the
`MESSAGES` table in [main.c](src/main.c) to change the message or RF settings.

From the repository root, select the board size with `-s` in the Nios II shell.

```sh
nios2shell ./hdl/quartus/build_bladerf.sh -b bladeRF-micro -r foxhunt -s A5
```
