# ps5-lightgun

Light guns natively on a jailbroken PS5 (PS5 OS, no Linux), inside your own homebrew titles. Two guns work:

- **Retro Shooter RS3 Reaper**: aim computed in the gun, calibration stored in the gun, recoil over its serial port.
- **Sinden Lightgun**: the gun films the screen; the bridge streams its camera, finds the white border around the
  picture at 60 fps, and turns that into the aim. Buttons over the gun's serial port after its handshake.

PS5 titles cannot reach USB from their sandbox, so the work is split in two:

```
 gun --USB--> reaperd.elf (payload, outside the sandbox)  --UDP 127.0.0.1:47011-->  your title
              libSceUsbd: claims the gun, decodes reports,  <--UDP 127.0.0.1:47012--  calibration, recoil
              Sinden: camera + border tracker + serial
              TCP :47013 log stream for the PC
```

| Folder | What |
|---|---|
| `bridge/` | `reaperd.elf`, the bridge payload (PS5 payload SDK), plus probes: `reaperd-probe.elf`, `sindenprobe.elf`, `sindencam.elf`. Host tests for the HID parser, the Sinden tracker and the Sinden serial protocol. |
| `common/reaper_link.h` | The UDP packet formats shared by the bridge and titles. |
| `title/` | Reaper Range (`PPSA99733`), a lightgun test range: menu, shooting range, calibration, button test, recoil modes; draws the Sinden border. Built on BlackBearReloaded's ps5-native-app-boilerplate (GPL-3.0-or-later, `470695e`). |
| `tools/` | Deploy and launch scripts (FTP, or the web file manager's HTTP API). |
| `docs/` | `protocol.md` (how the Reaper talks), `sinden.md` (the Sinden on PS5 OS), `references.md`. |

## Status

Seen working on a PS5 on firmware 12.70:

- RS3 Reaper: aim, all buttons, in-gun calibration, recoil modes.
- Sinden (blue, firmware 2.1): camera at 60 fps over isochronous transfers, border tracking (decode ~2 ms + find
  ~0.4 ms per frame), handshake, all ten buttons, calibration in camera space, game drawn inside the border.

Known limits: the Sinden needs all four border sides in view; replugging the Sinden leaks a little kernel USB
memory each time (see `docs/sinden.md`); Sinden recoil is not done yet.

## Build

```
make -C bridge test     # host tests (HID parser, Sinden tracker, Sinden protocol)
make -C bridge          # bridge/build/*.elf, needs the PS5 payload SDK (PS5_PAYLOAD_SDK, default /opt/ps5-payload-sdk)
make -C title           # title/dist/PPSA99733/ (fetches the pinned SDK into title/.deps on first use)
```

`PS5_PAYLOAD_SDK` and `PS5_HOST` (the console's address) can go in a `.env` file at the top (ignored by git).

## Run on the PS5

Needs a file manager payload with Launch ELF (`:8888`) and an FTP server (`:2121`), and the gun on a PS5 USB port.

```
tools/deploy-bridge.sh          # uploads the ELFs to /data/ps5-lightgun/ (FTP)
tools/upload-http.sh FILE DIR   # the same through the file manager, when FTP is not running
tools/launch.sh bridge          # starts the bridge; launching again replaces the running copy
tools/watch-log.sh              # follows the bridge log (also /data/ps5-lightgun/reaperd.log)
tools/deploy-title.sh           # updates /data/homebrew/PPSA99733; then start Reaper Range on the TV
```

In Reaper Range: the trigger shoots and picks; the stick or D-pad moves through the menu; hold front button 2
(Reaper) or the right front button (Sinden) to calibrate. Without a gun the DualSense aims (left stick) and
shoots (R2). With a Sinden connected the border turns on by itself and the game is scaled to fit inside it.

## Licence

GPL-3.0-or-later (`LICENSE`). Code taken from references keeps its notice and cites repo, commit and file next
to it; see `docs/references.md`. `bridge/third_party/stb_image.h` is public domain / MIT.
