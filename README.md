# Jetson Nano GPIO IRQ Latency Driver (`gpio_irq_lat`)

End-to-end threaded GPIO IRQ latency driver for **Jetson Nano (L4T R32.7.6, kernel `4.9.337-tegra`)** with an **STM32F446RE** hardware pulse stimulus and a minimal userspace reader.

```text
STM32F446RE PA8 / D7 (3.3 V PP) ─[1 kΩ]─> Nano Pin 18 (PB.07, gpiochip0 line 15)
  ─> gpiod_to_irq() (IRQ 114, IRQF_TRIGGER_FALLING | IRQF_ONESHOT)
  ─> gpio_irq_lat.ko (hard-IRQ timestamp -> threaded-handler start, in ns)
  ─> /dev/gpio_irq_lat (read() snapshot, ioctl(GIL_RESET))
  ─> userspace/gil_reader
```

## Project structure

```text
LATENCY_DRIVER/
├── .gitignore                 # Root ignore rules (build outputs, .env, IDE junk)
├── .env.example               # Template for local Nano/STM32 paths (committed)
├── README.md                  # This file
├── jetson-irq-driver/
│   ├── driver/
│   │   ├── gpio_irq_lat.c     # Platform + miscdevice threaded IRQ latency driver
│   │   ├── gpio_irq_lat.h     # Shared constants & GIL_RESET ioctl
│   │   └── Makefile           # all / w1 / clean
│   ├── dts/
│   │   └── gpio-irq-lat-overlay.dts   # DT node (shaurya,gpio-irq-lat, line 15)
│   ├── userspace/
│   │   ├── gil_reader.c       # read() snapshot + ioctl(GIL_RESET) client
│   │   └── Makefile           # -Wall -Wextra -O2
│   ├── stage0/                # Minimal hello.ko toolchain check
│   │   ├── hello.c
│   │   └── Makefile
│   ├── evidence/              # Raw captures + full test log (T01–T24)
│   └── README.md              # Driver-only quick reference
└── latency/                   # STM32F446RE CubeIDE stimulus generator project
    ├── Core/                  # Stimulus firmware (PA8 / D7, TIM2, USART2)
    ├── Drivers/               # CMSIS + STM32F4xx HAL
    ├── latency.ioc            # CubeMX pinout/clock config
    └── .gitignore             # Excludes Debug/, Release/, *.elf, *.launch
```

### What to push vs. what stays local (`.gitignore`)

| Commit & push | Never push (ignored) |
|---|---|
| `driver/*.{c,h}`, `Makefile`, `dts/*.dts`, `userspace/*.c`, `stage0/`, `evidence/`, `README.md`, `.env.example`, `.gitignore`, `latency/Core/`, `latency/Drivers/`, `latency/latency.ioc`, `*.ld`, `.project`/`.cproject`/`.mxproject` | `.env`, `*.ko`, `*.o`, `*.mod.c`, `*.symvers`, `*.order`, `.*.cmd`, `.tmp_versions/`, `*.dtbo`, `*.dtb`, `*.dts` dumps (`live.dts`), `gil_reader` binary, `latency/Debug/`, `latency/Release/`, `latency/.settings/`, `*.elf`, `*.map`, `*.list`, `*.launch`, `.vscode/`, `*.zip` |

Copy `.env.example` to `.env` for local reference (`NANO_HOST`, `NANO_USER`, `STM32_PORT`, etc.). No secrets or credentials are used by this project.

## Hardware setup

| Signal | STM32F446RE (`latency/`) | Wiring | Jetson Nano 40-pin header (J41) |
|---|---|---|---|
| Stimulus output | `PA8` / `D7` (`stimulus_op`, 3.3 V push-pull, idles HIGH) | `1 kΩ` series resistor | Pin 18 (`PB.07` / `gpiochip0` line 15) |
| Ground | `GND` | Direct wire | Pin 20 (or Pin 6) `GND` |

- **3.3 V logic only.** Never apply 5 V to Pin 18.
- **Pinmux prerequisite:** Pin 18 must already be muxed as GPIO input before `probe()` (verified in [01-baseline.txt](jetson-irq-driver/evidence/01-baseline.txt): `0x70003070 = 0x00006046` → `rsvd2`, pull-down, `E_INPUT=1`; Bank B `CNF = 0xf0`).
- **STM32 serial console:** USART2 at `115200 8N1` (`1`: 100@500 Hz, `2`: 1k@500 Hz, `3`: 10k@500 Hz, `4`: 10.1k@500 Hz, `5`: 10k@1 kHz, `s`: stop).

## Build, flash, deploy, and run

### 1. Flash STM32 stimulus (optional — only needed to run bursts)
Open `latency/` in **STM32CubeIDE**, run **Project → Clean**, **Build**, and **Flash/Run** onto the Nucleo-F446RE.

### 2. Apply Device Tree overlay on the Jetson Nano
Back up `/boot/extlinux/extlinux.conf` and your active boot DTB first.

```bash
cd jetson-irq-driver/dts
dtc -@ -I dts -O dtb -o gpio-irq-lat.dtbo gpio-irq-lat-overlay.dts
fdtoverlay -i /boot/<your-active-dtb>.dtb \
           -o <your-active-dtb>-gil.dtb gpio-irq-lat.dtbo
sudo cp <your-active-dtb>-gil.dtb /boot/
```

Add a `LABEL GpioIrqLat` entry in `/boot/extlinux/extlinux.conf` pointing `FDT` to `/boot/<your-active-dtb>-gil.dtb` (keep your previous entry as fallback), set `DEFAULT GpioIrqLat`, and `sudo reboot`.

Verify after reboot:
```bash
tr '\0' '\n' < /proc/device-tree/gpio-irq-lat/compatible
ls -ld /sys/bus/platform/devices/gpio-irq-lat
```

### 3. Build driver and reader on the Jetson Nano
```bash
cd jetson-irq-driver/driver && make w1
cd ../userspace && make
```

### 4. Load and use
```bash
sudo insmod jetson-irq-driver/driver/gpio_irq_lat.ko
grep gpio-irq-lat /proc/interrupts

sudo ./jetson-irq-driver/userspace/gil_reader         # read() text snapshot
sudo ./jetson-irq-driver/userspace/gil_reader reset   # ioctl(GIL_RESET)
```

Trigger a burst from the host PC (example: `3` = 10,000 edges @ 500 Hz):
```bash
stty -F /dev/ttyACM0 115200 raw -echo
timeout 23 cat /dev/ttyACM0 & sleep 0.2; printf '3' > /dev/ttyACM0; wait
```

Unload with: `sudo rmmod gpio_irq_lat`.

## Interface contract (one path per job)

- **Device node:** `/dev/gpio_irq_lat` (`miscdevice`, single instance)
- **`read()`:** snapshots `count`, `dropped`, `stored`, `overflow`, `capacity`, `min_ns`, `median_ns`, `p95_ns`, `max_ns`, `mean_ns` (snapshots on first read or `*ppos == 0`; `simple_read_from_buffer()` handles offsets/EOF).
- **`ioctl()`:** `GIL_RESET` clears counters and `stored`; any unknown command returns `-ENOTTY`.
- **Capacity:** 10,000 stored samples (`vzalloc`, 80 KB). Beyond 10,000, `count` and `overflow` keep incrementing while stored samples stop changing.

## Measured results (`4.9.337-tegra`, STM32 `PA8`/`D7`)

Metric: **hard-IRQ timestamp → threaded-handler start** (`ktime_get()`, ns shown below as µs/ms). Runs are reported individually and never pooled. Latency captures below were taken on the pre-simplification revision (same IRQ/timing path, before removing duplicate `write()` and `GIL_GET_STATS`).

| Run | Conditions | `count` | `stored` | `dropped` | `overflow` | `min` | `median` | `p95` | `max` | `mean` | Evidence |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Run 1 *(load 0.00→0.66)* | 10,000 @ 500 Hz *(not strictly idle at end)* | 10,000 | 10,000 | 0 | 0 | 18.2 µs | 321.5 µs | 381.2 µs | 762.9 µs | 227.3 µs | [05-latency-idle-run1.txt](jetson-irq-driver/evidence/05-latency-idle-run1.txt) |
| Run 2 *(load 0.18)* | 10,000 @ 500 Hz | 10,000 | 10,000 | 0 | 0 | 8.3 µs | 88.4 µs | 361.8 µs | 878.8 µs | 117.9 µs | [05-latency-idle-run2.txt](jetson-irq-driver/evidence/05-latency-idle-run2.txt) |
| Run 3 *(load 0.05)* | 10,000 @ 500 Hz | 10,000 | 9,997 | 3 | 0 | 15.3 µs | 356.4 µs | 391.3 µs | 6.38 ms | 339.1 µs | [05-latency-idle-run3.txt](jetson-irq-driver/evidence/05-latency-idle-run3.txt) |
| Loaded | 10,000 @ 500 Hz, 4× `yes >/dev/null` *(load 1.15)* | 10,000 | 10,000 | 0 | 0 | 4.0 µs | 5.2 µs | 370.8 µs | 805.9 µs | 125.9 µs | [06-latency-loaded.txt](jetson-irq-driver/evidence/06-latency-loaded.txt) |
| 1 kHz soak | 10,000 @ 1 kHz *(load 0.31)* | 10,000 | 9,999 | 1 | 0 | 4.7 µs | 58.5 µs | 119.1 µs | 705.7 µs | 70.6 µs | [06b-latency-1khz.txt](jetson-irq-driver/evidence/06b-latency-1khz.txt) |

## Validation summary

- **Behavior checks (final simplified build):** [09-behavior-tests.txt](jetson-irq-driver/evidence/09-behavior-tests.txt)
- **Load/unload robustness (`T18`):** `100/100` clean cycles — [07-load-unload-100.txt](jetson-irq-driver/evidence/07-load-unload-100.txt)
- **Code quality (`T19`/`T20`):** `checkpatch.pl` `0 errors, 0 warnings` (458 + 10 lines); `W=1` and `-Wall -Wextra -O2` zero warnings in project code — [08-checkpatch.txt](jetson-irq-driver/evidence/08-checkpatch.txt)
- **Clean-room build/trial (`T24`):** `1,000/1,000` (pre-simplification) — [10-cleanroom-t24.txt](jetson-irq-driver/evidence/10-cleanroom-t24.txt)

## Limitations and open unknowns

1. **Metric definition:** Measures **hard-IRQ timestamp → threaded-handler start** inside the kernel (`ktime_get()`), *not* external pin-edge-to-handler latency.
2. **Edges while masked / overrun:** Under `IRQF_ONESHOT`, edges arriving while the IRQ line is masked can be coalesced or dropped before the hard handler executes, and hard IRQs arriving while `sample_pending` is still set increment `dropped` without overwriting `t_hard`. Observed: `dropped=3` in Run 3 alongside a `6.38 ms` spike, `dropped=1` in the 1 kHz soak with `max_ns=705.7 µs`, and 2 missing edges in the invalidated `9998/10000` Run 1 attempt. Exact causes were **not traced/measured**.
3. **Loaded vs. unloaded median (not measured):** Median was lower under `4× yes` load (`5.2 µs`) than in the unloaded runs (`88.4–356.4 µs`). Possible reasons include C-state residency, CPU frequency scaling, and threaded-IRQ preemption — **none of these were logged**.
4. **`PA6` workaround (root cause unknown):** Initial STM32 wiring on `PA6` (`D12`) read static `in lo` / `in hi` with 0 edges. Moving `stimulus_op` to `PA8` (`D7`) worked, but the root cause on `PA6` was **not isolated**.
5. **Single instance:** Fixed `miscdevice` name (`"gpio_irq_lat"`). A second `gpio-irq-lat` DT node would collide on `misc_register()`.
6. **L4T 4.9 APIs:** Written for Jetson Nano L4T R32.7.6 (`4.9.337-tegra`), not mainline Linux.
