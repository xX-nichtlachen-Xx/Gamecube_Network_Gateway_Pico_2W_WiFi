# Third-party notices

This project as a whole is licensed under GPL-3.0-or-later (see
[LICENSE](LICENSE)). It builds on the following work.

## Dolphin Emulator

- Copyright 2008 Dolphin Emulator Project
- Licence: GPL-2.0-or-later, used here under version 3
- Source: <https://github.com/dolphin-emu/dolphin>, files
  `Source/Core/Core/HW/EXI/EXI_DeviceEthernet.cpp` and `.h`
- Used in: `lib/bba/bba.c` and `lib/bba/bba.h`. The register behaviour, the
  multicast hash, the address filter and the receive logic are based on it.
- Changes (November 2026): rewritten in C, separated from the emulator, split
  into a lock-free bus side and network side, with level-sensitive interrupts.

## libogc

- Source: <https://github.com/devkitPro/libogc>, file `libogc/bba.c`
- Used in: register names in `lib/bba/bba.h`, register sequences in
  `test/test_bba/test_bba.c`. Both are altered and are not the original software.
- Licence (Zlib):

> Copyright fincs, devkitPro
>
> This software is provided 'as-is', without any express or implied warranty.
> In no event will the authors be held liable for any damages arising from the
> use of this software.
>
> Permission is granted to anyone to use this software for any purpose,
> including commercial applications, and to alter it and redistribute it
> freely, subject to the following restrictions:
>
> 1. The origin of this software must not be misrepresented; you must not claim
>    that you wrote the original software. If you use this software in a
>    product, an acknowledgment in the product documentation would be
>    appreciated but is not required.
> 2. Altered source versions must be plainly marked as such, and must not be
>    misrepresented as being the original software.
> 3. This notice may not be removed or altered from any source distribution.

## Raspberry Pi Pico SDK

- Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd.
- Licence: BSD-3-Clause, see the comment at the top of the file
- Source: <https://github.com/raspberrypi/pico-sdk>, file
  `external/pico_sdk_import.cmake`
- Used in: `pico_sdk_import.cmake`, an unmodified copy that lets CMake find
  the SDK.

## Used when building (not part of this repository)

| Component                       | Licence                                                    |
| ------------------------------- | ---------------------------------------------------------- |
| Raspberry Pi Pico SDK           | BSD-3-Clause                                               |
| cyw43-driver (Wi-Fi driver)     | George Robotics licence: use only with Raspberry Pi chips  |
| CYW43439 Wi-Fi firmware         | supplied with cyw43-driver as a binary, without source     |
| TinyUSB (USB serial console)    | MIT                                                        |
