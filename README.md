# GameCube Broadband Gateway (Raspberry Pi Pico 2 W, Wi-Fi)

Connect the GameCube to your Wi-Fi. A Raspberry Pi Pico 2 W sits in between:
on the console's **Serial Port 1** it acts as the original Broadband Adapter
(DOL-015). On the other side it joins your **Wi-Fi network** and bridges the
console onto it. The console finds a real BBA (EXI ID `0x04020200`), so retail
LAN/online games, Swiss and homebrew need no patches.

```text
router / LAN  <-- Wi-Fi -->  Pico 2 W  <-- Serial Port 1 (EXI, up to 27 MHz) -->  GameCube
                             BBA model + PIO bus                                  "Broadband Adapter"
```

The console sits on your LAN like any other device and gets its own IP
address from your router. The Pico passes the frames on unchanged: there is no
NAT and no IP stack in between, and no PC is needed.

Free software under the [GNU GPL v3 or later](#licence). An unofficial hobby
project, not affiliated with or endorsed by Nintendo.

> **Use at your own risk.** You connect home-made hardware to your console.
> Wrong wiring can damage the console or the Pico. There is no warranty.

## Compatibility

### Console software

Every program brings its own BBA driver, and the drivers set up the
adapter's receive memory differently. The Pico accepts the layouts of these
drivers:

| Driver                  | Used by                           | Receive ring                       |
| ----------------------- | --------------------------------- | ---------------------------------- |
| Nintendo SDK (original) | retail games (Mario Kart, PSO, …) | pages 0x01–0x0f                    |
| devkitPro libogc        | older homebrew                    | pages 0x01–0x0f                    |
| libogc2 (since 2023)    | newer homebrew, e.g. gcremote     | pages 0x01–0x10, read in one sweep |
| Swiss                   | network loading, game patches     | its own driver                     |

### Other network adapters

The Pico emulates **only the original Broadband Adapter**. Swiss can also
drive other adapters: the W5500/W6100 (ETH2GC) and ENC28J60 (GCNet) chips.
For those, Swiss patches games so they believe a BBA is present. The Pico
needs none of that: to Swiss and to games it is a real BBA.

- Serial Port 1 holds one device: unplug a real BBA or an ETH2GC adapter
  before you connect the Pico.
- Remove any other network adapter in Serial Port 2 or a memory card slot
  while testing, so you know which one the software uses.
- The Modem Adapter (DOL-012) is not emulated.

## Supported boards

| Board                   | Chip   | Notes                                             |
| ----------------------- | ------ | ------------------------------------------------- |
| Raspberry Pi Pico 2 W   | RP2350 | default, recommended. Built for the Arm cores     |
| Raspberry Pi Pico W     | RP2040 | builds with `-DPICO_BOARD=pico_w`, untested       |

A board **with Wi-Fi** is needed (the "W"). The Wi-Fi chip only does 2.4 GHz.

A Linux Raspberry Pi (Pi 4, Pi 5, Zero) cannot do this job: its SPI
controller has no usable slave mode at 27 MHz, and Linux cannot guarantee an
answer within a microsecond.

## Wiring

Serial Port 1 is on the underside of the console. The bus is 3.3 V, so no level shifters.

|   SP1 pin | Signal | Pico 2 W | Pico pin | Direction       | Notes                          |
| --------: | ------ | -------- | -------: | --------------- | ------------------------------ |
|        10 | CS     | GP4      |        6 | console to Pico |                                |
|         4 | CLK    | GP3      |        5 | console to Pico | up to 27 MHz                   |
|         6 | DO     | GP2      |        4 | console to Pico | MOSI                           |
|         9 | DI     | GP5      |        7 | Pico to console | MISO, 33 or 47 ohm in series   |
|         3 | INT    | GP6      |        9 | Pico to console | open drain, active low         |
|         1 | EXTIN  | -        |        - | -               | tie to GND at the connector    |
| 2, 11, 12 | GND    | GND      |     3, 8 | -               | all of them if you can         |
|      7, 8 | 3.3 V  | -        |        - | -               | not connected, see power below |
|         5 | 12 V   | -        |        - | -               | **never connect**              |

All five signals sit on pins 3 to 9 of one header row. Pins are set in
[include/config.h](include/config.h). Any GPIO 0–22 or 26–28 works, but
**CLK must be an odd GPIO**: the firmware counts clock edges with a PWM
slice, and only odd pins are PWM counter inputs.

- Keep the wires a few centimetres long. This is a 27 MHz bus; long jumper
  wires will not work.
- **Power:** power the Pico from USB (a PC or a phone charger) and share only
  ground with the console. Leave the console's 3.3 V pins unconnected:
  whether they can carry the Wi-Fi chip's peaks is untested.
- **Power order:** the Pico must be running before the console is switched
  on. Software reads the Serial Port 1 device ID once at start-up and caches
  it. Plug the Pico in first, then switch the console on. It answers the
  console even while it is still looking for a network. The very first start
  after flashing is slower: the Pico then learns its MAC address from the Wi-Fi
  chip and remembers it. After that it answers before Wi-Fi is up.
- DI is shared with other devices, so the PIO drives it only while CS is low.
  The series resistor limits the damage if that ever goes wrong.

### PCB

You can use the [SP1ETH PCB layout](https://github.com/silverstee1/SP1ETH/tree/main/pcb)
as a connector for the GameCube's Serial Port 1.

## Build and flash

The easy way is the VS Code extension **Raspberry Pi Pico**: it installs the
SDK, the compiler and the tools.

1. *Import Project* on this folder. Board **Pico 2 W**, SDK 2.3.1 or later.
   Use the **Arm** toolchain, not RISC-V: the bus timing was worked out for
   the Arm cores.
2. *Compile Project*. The result is `build/gcbba.uf2`.
3. Hold **BOOTSEL** while plugging the Pico into USB, and copy
   `build/gcbba.uf2` onto the drive that appears.

This is a release build, without the serial console. For the console commands
below, use a [diagnostic build](#build-options).

From the command line, with the SDK checked out (submodules `lib/cyw43-driver`
and `lib/tinyusb` are needed, lwIP and btstack are not):

```sh
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -B build -G Ninja                 # add -DPICO_BOARD=pico_w for a Pico W
cmake --build build                     # -> build/gcbba.uf2
```

If you switch the board or the toolchain, delete the `build` folder first:
CMake keeps the old choice in its cache.

## Set up the Wi-Fi

The Pico keeps a list of networks. It tries them from first to last, over and
over, until one connects, and then stays there. There are two ways to fill the
list, and you can use both:

1. **Predefined**, in `include/wifi_credentials.h`. These are tried first. Copy
   [include/wifi_credentials.example.h](include/wifi_credentials.example.h) to
   that name and fill in your networks before you build. The file is
   git-ignored.

   ```c
   #define WIFI_NETWORKS              \
       { "Home",    "password1" },    \
       { "Hotspot", "password2" },    \
       { "OpenNet", "" }
   ```

2. **Saved over the serial console** of a [diagnostic build](#build-options),
   without rebuilding. Up to 8 networks, kept in the Pico's flash and tried after
   the predefined ones. They stay there when you flash a release build:

   | Command                      | Does                                                |
   | ---------------------------- | --------------------------------------------------- |
   | `wifi`                       | list the networks and how the last attempt went     |
   | `wifi add <ssid> <password>` | save a network, or the new password of a saved one  |
   | `wifi del <number>`          | forget a saved network                              |
   | `wifi use <number>`          | switch to a network now (until the next restart)    |

   Put an SSID with spaces in quotes: `wifi add "my net" password`. The
   password is taken as typed, without quotes. Leave it out for an open
   network.

Good to know:

- A network that is missing or refuses the password is skipped after a few
  seconds, one that does not answer after 15 seconds.
- After a drop-out the Pico tries the same network a few more times before it
  goes back to the list. Another network usually means another IP address,
  which a running game does not survive.
- While there is no connection, the console sees an unplugged network cable.
  Its MAC address is the same on every network.
- Do not use `wifi add` or `wifi del` while a game is running: writing to the
  flash stops the adapter for a moment.
- WPA2 (and WPA2/WPA3 mixed) networks work, WPA3-only networks do not.
  Networks with a login page or client isolation will not work well for games.

The serial console is the Pico's own USB port. Any baud rate works **except
1200**, which restarts the Pico into BOOTSEL (the usual Pico SDK reset trick).

## First run

With a [diagnostic build](#build-options):

1. Power the Pico. `status` should show `Wi-Fi         connected to "..."`.
2. Switch the console on and start something that uses the adapter (Swiss
   shows the detected BBA; a game's LAN mode works too).
3. `bus` shows what happened on the wire, `log` shows the last 64 frames.

| Command   | Shows                                                                 |
| --------- | --------------------------------------------------------------------- |
| `status`  | Wi-Fi state, the MAC address the console uses, frame counters         |
| `bus`     | frame counts, **late reads**, how early replies were, console's pause |
| `log`     | last EXI frames, decoded (register, value, timing), repeats counted   |
| `setup`   | last writes that set the adapter up, with the time                    |
| `late`    | last late reads, each after the frame before it                       |
| `regs`    | the adapter's main registers                                          |
| `clear`   | reset the bus counters                                                |
| `wifi`    | the network list, see [above](#set-up-the-wi-fi)                      |
| `reboot`  | restart                                                               |
| `bootsel` | restart into the USB drive for flashing                               |

## Build options

Set in [include/config.h](include/config.h), or on the CMake command line as a
list, for example `-DGCBBA_DEFINES="NET_RX_QUEUE=8;EXI_SYS_CLOCK_KHZ=200000"`.

By default you get a release build, without the console and the bus statistics.
It does not use USB at all, only its power:

- There are no `wifi` commands. Fill in `include/wifi_credentials.h` before you
  build, or save your networks with `wifi add` in a diagnostic build first.
- *Run Project* and `picotool` cannot restart it into BOOTSEL. To flash it
  again, hold **BOOTSEL** while plugging it in.

For a diagnostic build, with both, switch the CMake option `GCBBA_RELEASE` off in
a build folder of its own:

```sh
cmake -B build-diag -G Ninja -DGCBBA_RELEASE=OFF
cmake --build build-diag                # -> build-diag/gcbba.uf2
```

A `build` folder from before this was the default keeps the old choice in its
cache: run `cmake -B build -DGCBBA_RELEASE=ON` once, or delete the folder.
Once a diagnostic build runs, `picotool load -fx build-diag/gcbba.uf2` flashes
without the button, and so does the console command `bootsel`.

| Option                | Default                  | Meaning                                         |
| --------------------- | ------------------------ | ----------------------------------------------- |
| `ENABLE_CONSOLE`      | 0 (1 if diagnostic)      | USB serial console and boot messages            |
| `ENABLE_BUS_STATS`    | same as `ENABLE_CONSOLE` | `bus`, `log` and `clear` commands               |
| `EXI_SYS_CLOCK_KHZ`   | 250000                   | CPU and PIO clock                               |
| `EXI_VREG_VOLTAGE`    | `VREG_VOLTAGE_1_20`      | core voltage for that clock                     |
| `EXI_PIO_SYNC_BYPASS` | 0                        | skip the input synchroniser (about 8 ns)        |
| `WIFI_MAX_STORED`     | 8                        | networks `wifi add` can save (at most 16)       |
| `NET_RX_QUEUE`        | 16                       | Wi-Fi frames that can wait for the console      |
| `NET_RX_STALL_MS`     | 100                      | drop Wi-Fi frames if the console stalls so long |
| `NET_RX_REUSE_US`     | 1000                     | pause before receive memory is used again       |

- **`ENABLE_BUS_STATS`** notes each frame while it is still running, and the
  other core works the notes off, so it hardly delays the next frame.
- **`EXI_SYS_CLOCK_KHZ`**: 250 MHz is an overclock (the RP2350 is rated for
  150 MHz, the RP2040 for 200 MHz) that almost every chip handles at 1.20 V.
  The PIO needs about 4 cycles to react to a clock edge, so a faster clock
  leaves more margin at 27 MHz: about 15 ns at 250 MHz, about 10 ns at
  200 MHz. If a board is unstable, use 200000 with `VREG_VOLTAGE_1_10`. The
  Wi-Fi chip's SPI clock is adjusted to match automatically.

Keep the statistics on until `bus` shows 0 late reads on your console.

## Layout

```text
lib/bba/              BBA register and packet-memory model (portable C)
src/exi_phy.c         EXI bus: the PIO programs and the bus loop (core 1)
src/net_bridge.c      Wi-Fi: network list, layer-2 bridge on the CYW43439
src/main.c            start-up, clock, saved networks, console commands
include/config.h      pins, clock, build options
include/wifi_credentials.example.h  template for the predefined networks
test/test_bba/        host tests for the model
```

The host tests run on a PC with any C compiler:

```sh
gcc -std=c11 -Wall -Wextra -Ilib/bba test/test_bba/test_bba.c lib/bba/bba.c -o test_bba && ./test_bba
```

## Contributing

Contributions are welcome under the same licence, GPL-3.0-or-later. Please do
not submit code, symbols or disassembly taken from Nintendo's SDK or from games.

## Licence

Copyright (C) 2026 The GameCube Broadband Gateway authors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the GNU General Public License for more details.

The full text is in [LICENSE](LICENSE). It is also available at
<https://www.gnu.org/licenses/>.

**Source only.** This project does not offer ready-made firmware files: a build
contains your Wi-Fi passwords if you use `wifi_credentials.h`, and it links the
CYW43439 Wi-Fi firmware, which comes as a binary without source code under the
cyw43-driver licence (use with Raspberry Pi chips only).

## Credits

Code this project is based on (details and licence texts in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)):

- [Dolphin Emulator](https://github.com/dolphin-emu/dolphin), GPL-2.0-or-later:
  parts of the adapter model in `lib/bba`.
- [libogc](https://github.com/devkitPro/libogc), Zlib: register names and the
  register sequences used in the tests.
- [libogc2](https://github.com/extremscorner/libogc2): its BBA driver's
  receive-ring layout, which the model supports.
- [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk),
  BSD-3-Clause: `pico_sdk_import.cmake`.

Hardware reference:

- [SP1ETH](https://github.com/silverstee1/SP1ETH): Serial Port 1 pinout and
  connector PCB.

Nintendo and GameCube are trademarks of Nintendo. They are used here
only to describe compatibility.
