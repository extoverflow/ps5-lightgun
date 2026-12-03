# The Sinden Lightgun on PS5 OS

Main reference: sindenrs, a clean-room Linux driver in Rust (https://github.com/schlarpc/sindenrs @ `9c287a7`, MIT:
`docs/notes.md`, `src/ids.rs`, `src/protocol/`, `src/gun.rs`). Second: OpenSinden
(https://github.com/djalexkidd/opensinden @ `210c993`, WTFPL). Everything under "Seen on the PS5" was measured on a
PS5 on firmware 12.70 with a blue Sinden (gun firmware 2.1).

## How it works (unlike the Reaper)

The gun does not know where it points. Its camera films the screen; the **host** finds a white border drawn
around the picture and computes the aim. The vendor driver also sends the aim back to the gun (command 40,
0..32767), which then reports it on the gun's own HID mouse; this bridge does that too, but titles get the aim
from the bridge directly.

## USB

- Gun MCU (Arduino Leonardo style: CDC serial 115200 + HID mouse/keyboard): VID `16c0`, PID `0f01` blue,
  `0f02` red, `0f38` black / shotgun P1, `0f39` player 2. Bootloader after a reset: `2341:0036` (~4 s).
- Camera: a separate UVC device behind the gun's internal hub. sindenrs lists `32e4:9210`, `05a3:9210`,
  `16d0:0109`; the gun measured here has `16d0:1098` "SindenCamD".
- Serial frames: `AA <cmd> <4 bytes> BB`. Streaming and button reports are gated by a mutual SHA-256 challenge
  (commands 110 and 109) with fixed constants (sindenrs `src/protocol/auth.rs`; no per-device key).
- **Hazard**: an auth command whose 32-byte payload does not follow leaves the firmware waiting for it and deaf to
  everything else; once its receive banks fill it refuses USB writes. Recovery: 32 bytes in one write, or a
  replug, or the 1200-baud DTR-low bootloader touch.
- Buttons over serial only after command 50: `FE s1 s2 96` on every change. Recoil: 161/167/172, test shot 168.

## Seen on the PS5

### Enumeration

- Gun `16c0:0f39` (a blue gun set up as player 2), "SindenLightgun". if0 CDC control (interrupt IN 0x81),
  if1 CDC data (bulk OUT 0x02, IN 0x83, 64 B), if2 HID (interrupt IN 0x84). The system's driver is bound only
  on if2; the bridge detaches it.
- Camera `16d0:1098`, UVC 1.0. MJPEG 640x480, 320x240, 160x120, 352x288, 480x480, 450x450, 240x240, 288x288 at
  60 fps; YUY2 at 30 fps. Isochronous endpoint 0x81, alt 1/2/3 = 1020 B ×1/×2/×3 per microframe. No system
  driver on it.
- libSceUsbd exports libusb's async and isochronous API (AllocTransfer, Fill{Bulk,Iso}Transfer,
  SetIsoPacketLengths, SubmitTransfer, HandleEvents…); the transfer struct is libusb's public layout (the bridge
  checks it at run time).

### Camera streaming

- **Alt 1 works** (8 MB/s): MJPEG 640x480 at 61 fps with manual exposure 1.8 ms (UVC camera terminal: AE mode
  manual, exposure 18 × 100 µs). **Alt 2 and 3 fail**: the kernel cannot allocate their DMA buffers
  (klog `usb_pc_alloc_mem: Fail: bus_dmamem_alloc(12)`).
- A camera left at alt 1 by an earlier process ignores a new commit: set alt 0 before probe/commit.
- **Crash**: CancelTransfer on running iso transfers, then SetInterfaceAltSetting(0), segfaults inside
  libSceUsbd. The bridge never cancels or changes the alt setting after streaming: it stops resubmitting and lets
  transfers drain.
- **USB memory**: handles left open that way keep their kernel DMA buffers even after the process exits. A loop
  of camera restarts exhausted it, after which nothing on the gun worked until the console was restarted. The
  bridge starts the camera at most once per gun connection and four times per run; each replug of the gun
  still leaks one camera handle.
- Video does not depend on the gun's handshake.

### Tracking

Our own tracker (bridge/sinden_vision.c, the approach after sindenrs's notes): half-resolution threshold mask,
connected components, the ring = a large component with a dark centre that does not touch the frame edge;
sub-pixel outer boundary; lens division model k1 = -0.19 fitted on real frames; RANSAC line per side; corners;
homography to the screen. On the PS5: MJPEG decode ~2 ms + find ~0.4 ms per frame, the border found in every
frame whenever all four sides were in view. Aiming beside the TV (border cut by the camera frame) is reported as
off screen. Border drawn by the title: white 3.0 % of the height, black gap 1.5 %, game scaled inside.

### Serial handshake

- Firmware 2.1. Sync bulk reads with timeouts (from 20 to 250 ms) kept losing the gun's replies: the gun sends
  each 32-byte reply in **two USB packets** (28 + 4, 13 + 19 bytes seen), and the second piece went missing.
  With four async bulk IN transfers always queued, no timeout, never cancelled (like Linux cdc-acm), the
  handshake passes on the first try: answer 339 ms, challenge 299 ms, verdict `true\n` 17 ms.
- A lost 109 challenge leaves the gun waiting for our 32-byte answer (the hazard above): a replug clears it.

### Buttons

`s1`: 01 trigger, 02 reload, 04 left front, 08 right front, 10 left back, 20 right back. `s2`: 01 up, 02 down,
04 left, 08 right (the D-pad). The bridge maps them to the link's button bits (reload → thumb, left front →
front 1, right front → front 2, left back → palm, right back → stick press).

### Calibration

In camera space: for each target the player shoots, the bridge maps the target through the inverse homography of
the latest frame (at most 150 ms old) into the image; the offset of that point from the image centre is the gun's
line of sight. The per-axis median over the shots is saved in `/data/ps5-lightgun/sinden.conf`. Shots more than
20 % of the screen away from their target are rejected.
