# JSRF controller input

The retail hardware information in `kernel_bridge.c` selects one OHCI
controller at FED00000 (MCP revision B1, XPP 001BD108). Flags bit zero
is clear. At 001C091B the game takes the no-hub path through 001C0757,
which subtracts one from the root port and XORs the result with 2.
HC1 has separate registers and carries no player input.

| Player | SDL slot and XPP index | HC0 root port | Status offset |
| --- | --- | --- | --- |
| 1 | 0 | 3 | 5C |
| 2 | 1 | 4 | 60 |
| 3 | 2 | 1 | 54 |
| 4 | 3 | 2 | 58 |

Slot zero stays present for the keyboard, scripts and playback. Slots
one through three follow SDL attachment. The input layer scans for new
devices about once a second even before XPP starts polling. Existing
controllers keep their slots. XPP reads current connections at 001BD2F1
before enabling hub interrupts at 001BD31F. Pads present at reset are
visible in that scan. Later changes latch in the port and interrupt status
registers. Removing a pad
invalidates its address and releases the free camera's last stick sample.

XPP resets one port at a time. That pad answers at address zero until
SET_ADDRESS completes. Each pad keeps its own address, configuration and
control reply across packets. XPP asks for the XID descriptor (001BE77E),
initial report (001BE584) and motor and input capabilities (001C3CCF and
001C3D7C). Interrupt IN reports carry 20 bytes. Six-byte OUT reports
carry two little-endian motor strengths after the ID and length.
The worker targets the endpoint's 4 ms interval. The guest lock protects
host input and descriptor walks. The kernel delivers vector 1 after the
walk. The XPP DPC consumes the HCCA done chain before acknowledging WDH.
The ISR at 001C288F extends the frame count on each transition of bit 15.
This keeps XPP's next-frame waits valid across the 16-bit HCCA wrap.

The recompiler must regenerate the game bodies when moving from the old
pad overrides. XPP handles discovery, handles, polling and feedback.
The state wrapper calls the generated 001C3E14 first. On success it
follows the handle to the packed XID record and USB node and reads the
logical port at node offset 14 hex. Scripts, keyboard movement, recording
or playback, free camera and photo mode run in that order. The wrapper
updates only the packet number and 18 gamepad bytes. Recording stays
synchronized to guest reads even when multiple USB polls occur per frame.

`tests/usb_interrupt` drives production MMIO, DMA, XID and interrupt
delivery with synthetic host slots and guest descriptors. `override_returns`,
`pad`, `playback` and `rumble` cover the state wrapper and controls.
Hosted tests omit the game image. Check startup, multiplayer, hotplug
and recorded routes manually on builds with regenerated guest code.
