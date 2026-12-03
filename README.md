# ps5-lightgun

Light guns natively on a jailbroken PS5 (PS5 OS, no Linux), inside your own homebrew titles. Two guns work:

- **Retro Shooter RS3 Reaper**: aim computed in the gun, calibration stored in the gun, recoil over its serial port.
- **Sinden Lightgun**: the gun films the screen; the bridge streams its camera, finds the white border around the
  picture at 60 fps, and turns that into the aim. Buttons over the gun's serial port after its handshake.

PS5 titles cannot reach USB from their sandbox, so the work is split in two: a payload, `reaperd.elf`, runs outside
the sandbox, reads the gun, and talks to the title over localhost UDP (packet formats in `common/reaper_link.h`).

```mermaid
sequenceDiagram
    autonumber
    participant G as Light gun<br/>(USB)
    participant B as reaperd.elf<br/>(payload, outside the sandbox)
    participant T as Your title<br/>(sandboxed, no USB)
    participant P as PC

    B->>G: claim the gun through libSceUsbd
    T->>B: HELLO (UDP 127.0.0.1:47012)
    loop every gun report or camera frame, and at least every 50 ms
        G->>B: Reaper: HID report / Sinden: camera frame + buttons
        Note over B: Sinden: find the border, compute the aim
        B->>T: RlState: aim, buttons, status (UDP 127.0.0.1:47011)
    end
    T->>B: calibration step or recoil (UDP 127.0.0.1:47012)
    B->>G: Reaper: calibration bytes / serial command (recoil)
    Note over B: Sinden: calibration happens in the bridge
    B->>T: result
    B-->>P: log stream (TCP :47013)
```

| Folder | What |
|---|---|
| `bridge/` | `reaperd.elf`, the bridge payload (PS5 payload SDK), plus probes: `reaperd-probe.elf`, `sindenprobe.elf`, `sindencam.elf`. Host tests for the HID parser, the Sinden tracker and the Sinden serial protocol. |
| `common/reaper_link.h` | The UDP packet formats shared by the bridge and titles. |
| `title/` | Reaper Range (`PPSA99733`), a lightgun test range: menu, shooting range, calibration, button test, recoil modes; draws the Sinden border. Built on BlackBearReloaded's ps5-native-app-boilerplate (GPL-3.0-or-later, `470695e`). |
| `tools/` | `watch-log.sh` (follows the bridge's log stream) and `check-eboot.sh` (checks the title's ELF segments). |
| `docs/` | `protocol.md` (how the Reaper talks), `sinden.md` (the Sinden on PS5 OS), `references.md`. |

## Status

Seen working on a PS5 on firmware 12.70:

- RS3 Reaper: aim, all buttons, in-gun calibration, recoil modes.
- Sinden (blue, firmware 2.1): camera at 60 fps over isochronous transfers, border tracking (decode ~2 ms + find
  ~0.4 ms per frame), handshake, all ten buttons, calibration in camera space, game drawn inside the border.

Known limits: the Sinden needs all four border sides in view; replugging the Sinden leaks a little kernel USB
memory each time (see `docs/sinden.md`); Sinden recoil is not done yet.

## Build

### Dependencies

| What | Needed for | Install (Ubuntu 24.04) |
|---|---|---|
| GCC or Clang for the host, Make | `make -C bridge test` (host tests, with AddressSanitizer) | `sudo apt install build-essential` |
| Clang 18 and lld 18 | the bridge and the title (both cross-compile for the PS5 with LLVM) | `sudo apt install clang-18 lld-18` |
| [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk) v0.45 | the bridge | see below |
| curl, wget, unzip, tar, git, pkg-config, Python 3 with venv | the title: its first build downloads the pinned PS5 payload SDK (v0.42) and zlib into `title/.deps/` and checks their digests | `sudo apt install curl wget unzip tar git pkg-config python3 python3-venv` |
| numpy, Pillow, DejaVu Sans Bold | only to redraw the home screen art (`title/tools/make-artwork.py`); the drawn files are in the repo | `sudo apt install python3-numpy python3-pil fonts-dejavu-core` |

The PS5 payload SDK for the bridge: download the release and unpack it; the default location is
`/opt/ps5-payload-sdk`, anywhere else is set with `PS5_PAYLOAD_SDK`:

```
wget https://github.com/ps5-payload-dev/sdk/releases/download/v0.45/ps5-payload-sdk.zip
sha256sum ps5-payload-sdk.zip   # 5fac64093d0e3e69f2584ce7935f24f703f622d9681f1495c85b9f00d1291a2c
sudo unzip ps5-payload-sdk.zip -d /opt        # gives /opt/ps5-payload-sdk
```

`make -C title doctor` checks the title's tools before its first build (it is the boilerplate's check: it also
asks for clang-format and clang-tidy, which only its lint targets use).

### Commands

```
make -C bridge test     # host tests (HID parser, Sinden tracker, Sinden protocol); no SDK needed
make -C bridge          # bridge/build/*.elf; PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk if not in /opt
make -C title           # title/dist/PPSA99733/
tools/check-eboot.sh    # checks the title's ELF segments
```

`PS5_PAYLOAD_SDK` and `PS5_HOST` (the console's address, for `tools/watch-log.sh`) can also go in a `.env` file at
the top of the repo (ignored by git).

### Tested on

Built and tested on Ubuntu 24.04.5 LTS (x86-64) with Clang and lld 18.1.3, GCC 13.3.0, GNU Make 4.3, Python 3.12.3
and the PS5 payload SDK v0.45 (bridge) and v0.42 (title, fetched by its build), starting from a fresh clone in an
empty environment. The art was drawn with Pillow 12.3.0 and numpy 1.26.4; other Pillow versions draw the text a
few pixels differently. Run on a PS5 with firmware 12.70.

## Run on the PS5

Needs a jailbroken PS5 with a way to copy files to it (an FTP server or a file manager payload), a way to start a
payload ELF (a file manager's Launch ELF, or an ELF loader), something that installs a homebrew title folder
(such as ShadowMountPlus), and the gun on a PS5 USB port.

1. **Copy the bridge**: put `bridge/build/reaperd.elf` in `/data/ps5-lightgun/` on the console. Its log
   (`reaperd.log`) and the Sinden calibration (`sinden.conf`) are written there too.
2. **Start the bridge**: launch `/data/ps5-lightgun/reaperd.elf` as a payload: from a file manager's Launch ELF,
   an ELF loader or a payload manager, or add it to the payload manager's autoload so it starts by itself after
   the jailbreak. It keeps running in the background, also while no title is open; launching it again replaces
   the running copy.
3. **Install the title**: copy the folder `title/dist/PPSA99733/` to `/data/homebrew/PPSA99733` (copy
   `sce_sys/param.json` last: an installer may pick up the folder as soon as it looks complete). Or let the
   boilerplate's FTP deploy do it: `make -C title deploy PS5_HOST=<ps5-address>`.
4. **Play**: start Reaper Range from the home screen.
5. **Watch the log** (optional): `tools/watch-log.sh` follows the bridge's log stream on TCP port 47013 and keeps
   a copy in `logs/`; the same text is in `/data/ps5-lightgun/reaperd.log`.

To update the title's home screen art after changing it, delete the title from its tile (Options, Delete) and let
the installer pick up the folder again: the system keeps its own copy of the art from the first install.

In Reaper Range: the trigger shoots and picks; the stick or D-pad moves through the menu; hold front button 2
(Reaper) or the right front button (Sinden) to calibrate. Without a gun the DualSense aims (left stick) and
shoots (R2). With a Sinden connected the border turns on by itself and the game is scaled to fit inside it.

## Licence

GPL-3.0-or-later (`LICENSE`). Code taken from references keeps its notice and cites repo, commit and file next
to it; see `docs/references.md`. `bridge/third_party/stb_image.h` is public domain / MIT.
