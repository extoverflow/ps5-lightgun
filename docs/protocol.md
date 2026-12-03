# How the RS3 Reaper talks to a host, and how we reach it on PS5 OS

Research written before the first console tests; facts are cited. What has since been seen working is listed
in the README.

## The gun

- No driver: it enumerates as standard USB HID. Retro Shooter: "the lightguns are recognized like a mouse and
  keyboard they can be used without any drivers on a PC" (https://retroshooter.com/compatibility/).
- Linux names its input devices `3AGAME 3A-3H Retro Shooter N` (N = player 1–4), plus a gamepad device that
  Batocera disables ("Gamepad event must be disabled, this mode is unsupported for now")
  (batocera.linux `package/batocera/controllers/guns/retroshooter-guns/99-retroshooter-guns.rules`, commit
  `f0356f5`).
- Aim is computed in the gun and reported as **absolute** X/Y: Batocera's calibrator copies the merged
  device's `ABS_X`/`ABS_Y` ranges (`batocera-retroshooter-calibrator`, same commit).
- Buttons (Batocera `retroshooter-guns-add`, RS3 Reaper block, player 1): trigger `BTN_LEFT`, front button 1
  `KEY_1`, front button 2 `KEY_5` (held: `KEY_ESC`), stick button `KEY_Q`, thumb `BTN_RIGHT`, palm
  `BTN_MIDDLE`, stick = arrow keys. Players 2–4 use other keys: front `2/6`, `3/7`, `4/8`; stick button
  `S`, `T`, `Y`; stick `U V W X`, `R F D G`, `I K J L`.
- MiSTer needs the gun in joystick mode (MiSTer forum guide, https://misterfpga.org/viewtopic.php?t=9166,
  seen only as a search snippet).
- USB VID:PID: **not found in any public source**. The probe logs it.

## Calibration (stored in the gun)

Two-byte writes to the gun's hidraw node (Batocera `batocera-retroshooter-calibrator`, GPL-3.0; also
https://github.com/bl1tmaps/RetroshooterRS3Calibrator, GPL-2.0, `calibrate.py:210-252`):

| Bytes | Meaning |
|---|---|
| `AA 66` | start; the target is shown at the centre |
| `AA B1` | centre shot taken; next target top-left (10 %, 10 %) |
| `AA B2` | top-left taken; next bottom-right (90 %, 90 %) |
| `AA B3` | bottom-right taken; next top-right (90 %, 10 %) |
| `AA B4` | top-right taken |
| `AA B5` | commit |
| `AA B6` | cancel |

Batocera enters it after the calibration button (front button 2) is held 3 s.

What a hidraw write becomes on USB (Linux `drivers/hid/usbhid/hid-core.c`): the first byte is taken as the
report ID. `0xAA` is not 0, so the whole 2-byte buffer is sent: on the interface's **interrupt OUT** endpoint
if it has one (`usbhid_output_report`), else as **SET_REPORT** (Output, report ID 0xAA:
`wValue = 0x02AA`, data `AA xx`) on the control endpoint (`usbhid_set_raw_report`). The bridge does the same.
Which HID interface Batocera writes to is not obvious from its scripts: **unverified**, the probe shows which
interface has an OUT endpoint.

## Recoil and feedback (USB serial)

Hook Of The Reaper's Reaper profile (https://github.com/Fusion-Lightguns/Hook-Of-The-Reaper, GPL-3.0,
`data/rs3Reaper.hor`, `Global.h:67-93`), sent as raw ASCII on the gun's COM port (`HookCOMPort.cpp:137-160`,
no terminator):

`ZS` open (LEDs on) · `ZZ` damage/shake · `Z5` recoil · `Z6` reload · `Z0` hold slide back · `ZR` auto LED ·
`ZW` 16:9 · `ZN` 4:3 · `ZJ` joystick mode · `ZM` keyboard/mouse mode · `ZX` close.

A COM port on USB means a CDC-ACM interface pair (class 0x02 + data class 0x0A, bulk IN/OUT). **Unverified**
for the Reaper. Recoil needs the 24 V hub: "The recoil will not function with USB only"
(https://retroshooter.com/?p=22789).

## PS5 OS side

- PS5 homebrew titles run in a sandbox without `libSceUsbd`; a payload started outside it (elfldr, or the
  file manager's Launch ELF) can `dlopen("libSceUsbd.sprx")`, claim a device and forward its state to an app
  over localhost UDP (https://github.com/slashbot28/Buzz-USB-drivers-for-PS5 @ `4219a8f`, GPL-3.0,
  `buzz_bridge/buzz_bridge.c:113-170`).
- `libSceUsbd` is libusb-1.0 under other names (`sceUsbdGetDeviceList`, `sceUsbdOpen`,
  `sceUsbdClaimInterface`, `sceUsbdInterruptTransfer`, `sceUsbdControlTransfer`, `sceUsbdBulkTransfer`,
  `sceUsbdDetachKernelDriver`, `sceUsbdAttachKernelDriver`…; OpenOrbis PS4 toolchain `include/orbis/Usbd.h`).
- Alternative transport: FreeBSD `ugen` nodes with the USB ioctls; detached devices return only on replug
  (https://github.com/rbalage/mkb-global @ `ea933e6`, GPL-3.0, `docs/HID.md` §3).
- `libSceMouse` gives **relative** motion only (ps5-native-gamepad-input-research `KEYBOARD-MOUSE.md:180-188`),
  so it cannot carry the gun's absolute aim; raw reports are needed.
- `libScePad` knows a `gun` device class (9) (`include/ps5_pad.hpp`), unexplored.
- Sony's HID driver may have put the gun's boot interfaces into boot protocol (3-byte relative mouse
  reports). After claiming, the bridge sends SET_PROTOCOL(report) so the absolute reports come back.
