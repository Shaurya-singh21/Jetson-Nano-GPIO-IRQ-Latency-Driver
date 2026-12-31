# 🛠️ Jetson Nano GPIO IRQ Latency Driver

**Measure how fast a GPIO interrupt wakes up its threaded handler — on real hardware.**

An STM32F446RE sends pulses to a Jetson Nano. The Nano runs a small Linux kernel driver that timestamps each falling edge in the hard IRQ handler, then timestamps again when the threaded handler starts. The gap between the two is the latency. A small userspace program reads the results.

![Jetson Nano](https://img.shields.io/badge/Board-Jetson%20Nano-76B900?logo=nvidia&logoColor=white)
![Kernel](https://img.shields.io/badge/Kernel-4.9.337--tegra-333333)
![STM32](https://img.shields.io/badge/MCU-STM32F446RE-03234B?logo=stmicroelectronics&logoColor=white)
![C](https://img.shields.io/badge/Language-C-00599C?logo=c&logoColor=white)

---

## ✨ Highlights

- **Real hardware, real numbers** — every result below was measured on a Jetson Nano with an STM32 sending the pulses. No simulated data.
- **Threaded IRQ, done properly** — the hard handler only takes a timestamp and wakes the thread. All the work happens in the threaded handler, where sleeping is allowed.
- **One path per job** — `read()` gives you the stats, `ioctl(GIL_RESET)` resets them. No duplicate ways to do the same thing.
- **10,000 samples per run** — min, median, p95, max and mean, over 10,000 edges, repeated three times plus a loaded run and a 1 kHz soak.
- **Honest about what it does not measure** — this is hard-IRQ to threaded-handler start, not pin-edge to handler. The limits are listed, not hidden.

### 📊 At a glance

|              |                                                        |
| ------------ | ------------------------------------------------------ |
| **Target**   | Jetson Nano, L4T R32.7.6, kernel `4.9.337-tegra`       |
| **Stimulus** | STM32F446RE, PA8 / D7, 3.3 V push-pull, idles HIGH     |
| **Signal**   | 1 kΩ series resistor into Nano pin 18 (PB.07, line 15) |
| **IRQ**      | 114, falling edge, `IRQF_ONESHOT`                      |
| **Driver**   | Platform + miscdevice, `/dev/gpio_irq_lat`             |
| **Samples**  | 10,000 per run, 80 KB buffer                           |
| **Reader**   | `gil_reader`, plain C, `read()` + `ioctl()`            |
| **Style**    | `checkpatch.pl` 0 errors, 0 warnings                   |

---

## 🧭 Table of Contents

1. [How It Works](#-1-how-it-works)
2. [Hardware & Wiring](#-2-hardware--wiring)
3. [Repository Structure](#-3-repository-structure)
4. [Build & Run](#-4-build--run)
5. [Results](#-5-results)
6. [Interface](#-6-interface)
7. [Limitations & Open Unknowns](#-7-limitations--open-unknowns)
8. [Skills Demonstrated](#-8-skills-demonstrated)

---

## 🏗️ 1. How It Works

A pulse falls on pin 18. The GPIO controller raises IRQ 114. Two timestamps are taken:

1. **Hard IRQ handler** — runs in interrupt context, cannot sleep. It only records `ktime_get()` and wakes the thread.
2. **Threaded handler** — runs in process context, can sleep. It records `ktime_get()` again. The difference is one latency sample.

Samples go into a 10,000-entry buffer. When the buffer is full, new edges still count, but the oldest samples stay — `count` and `overflow` keep going up, `stored` stops at 10,000.

```
STM32 PA8 / D7 ─[1 kΩ]─> Nano pin 18 (PB.07, line 15)
  ─> IRQ 114, falling edge
  ─> hard handler: timestamp, wake thread
  ─> threaded handler: timestamp, store sample
  ─> /dev/gpio_irq_lat
  ─> gil_reader
```

## 🔌 2. Hardware & Wiring

| Signal   | STM32F446RE                           | Wiring               | Jetson Nano (J41)       |
| -------- | ------------------------------------- | -------------------- | ----------------------- |
| Stimulus | PA8 / D7, 3.3 V push-pull, idles HIGH | 1 kΩ series resistor | Pin 18 (PB.07, line 15) |
| Ground   | GND                                   | Direct wire          | Pin 20 (or pin 6)       |

- **3.3 V only.** Never put 5 V on pin 18.
- **Pin 18 must be a GPIO input before the driver loads.** Its alternate function is SPI2_CS0, so if the pinmux says SPI, the IRQ never fires. Set it to GPIO in the device tree first.
- **STM32 serial console:** USART2, 115200 8N1. Send `1` for 100 edges @ 500 Hz, `2` for 1,000, `3` for 10,000, `4` for 10,100, `5` for 10,000 @ 1 kHz, `s` to stop.

## 📂 3. Repository Structure

```
LATENCY_DRIVER/
├── README.md                  # This file
├── .env.example               # Copy to .env, fill in your own Nano details
├── .gitignore
├── jetson-irq-driver/
│   ├── README.md              # Driver-only quick reference
│   ├── driver/
│   │   ├── gpio_irq_lat.c     # Platform + miscdevice IRQ latency driver
│   │   ├── gpio_irq_lat.h     # GIL_RESET ioctl
│   │   └── Makefile
│   ├── dts/
│   │   └── gpio-irq-lat-overlay.dts   # DT node, line 15
│   ├── userspace/
│   │   ├── gil_reader.c       # read() snapshot + ioctl(GIL_RESET)
│   │   └── Makefile
│   └── stage0/
│       ├── hello.c            # Minimal hello.ko toolchain check
│       └── Makefile
└── latency/                   # STM32F446RE CubeIDE stimulus project
    ├── Core/                  # Stimulus firmware (PA8, TIM2, USART2)
    ├── Drivers/               # CMSIS + STM32F4xx HAL
    ├── latency.ioc            # CubeMX pinout / clock config
    └── .gitignore
```

What is **not** in this repo, on purpose: the `evidence/` folder (raw terminal captures). It lives only on my machine — see section 7 for why, and how to make a clean copy if you share it.

## 💻 4. Build & Run

### Flash the STM32 stimulus

Open `latency/` in STM32CubeIDE, then **Project → Clean**, **Build**, **Flash/Run** onto the Nucleo-F446RE. Only needed to run bursts.

### Apply the device tree overlay (on the Nano)

Back up `/boot/extlinux/extlinux.conf` and your active boot DTB first.

```bash
cd jetson-irq-driver/dts
dtc -@ -I dts -O dtb -o gpio-irq-lat.dtbo gpio-irq-lat-overlay.dts
fdtoverlay -i /boot/<your-active-dtb>.dtb \
           -o <your-active-dtb>-gil.dtb gpio-irq-lat.dtbo
sudo cp <your-active-dtb>-gil.dtb /boot/
```

Add a `LABEL GpioIrqLat` entry in `/boot/extlinux/extlinux.conf` pointing `FDT` to the new DTB (keep your old entry as fallback), set `DEFAULT GpioIrqLat`, and reboot.

Check it after reboot:

```bash
tr '\0' '\n' < /proc/device-tree/gpio-irq-lat/compatible
ls -ld /sys/bus/platform/devices/gpio-irq-lat
```

### Build the driver and reader (on the Nano)

```bash
cd jetson-irq-driver/driver && make w1
cd ../userspace && make
```

### Load and use

```bash
sudo insmod jetson-irq-driver/driver/gpio_irq_lat.ko
grep gpio-irq-lat /proc/interrupts

sudo ./jetson-irq-driver/userspace/gil_reader        # read the stats
sudo ./jetson-irq-driver/userspace/gil_reader reset  # reset the counters
```

Send a burst from the STM32 console, then read. To unload: `sudo rmmod gpio_irq_lat`.

## 📊 5. Results

Metric: **hard-IRQ timestamp → threaded-handler start**, in nanoseconds, shown here as µs / ms. Each run is 10,000 edges and is reported on its own — never pooled. These runs were taken on the pre-simplification revision (same IRQ and timing path, before the duplicate `write()` and `GIL_GET_STATS` paths were removed).

| Run        | Conditions                                       |  count | stored | dropped |     min |   median |      p95 |      max |     mean |
| ---------- | ------------------------------------------------ | -----: | -----: | ------: | ------: | -------: | -------: | -------: | -------: |
| Run 1      | 10,000 @ 500 Hz, load 0.00 → 0.66                | 10,000 | 10,000 |       0 | 18.2 µs | 321.5 µs | 381.2 µs | 762.9 µs | 227.3 µs |
| Run 2      | 10,000 @ 500 Hz, load 0.18                       | 10,000 | 10,000 |       0 |  8.3 µs |  88.4 µs | 361.8 µs | 878.8 µs | 117.9 µs |
| Run 3      | 10,000 @ 500 Hz, load 0.05                       | 10,000 |  9,997 |       3 | 15.3 µs | 356.4 µs | 391.3 µs |  6.38 ms | 339.1 µs |
| Loaded     | 10,000 @ 500 Hz, 4× `yes > /dev/null`, load 1.15 | 10,000 | 10,000 |       0 |  4.0 µs |   5.2 µs | 370.8 µs | 805.9 µs | 125.9 µs |
| 1 kHz soak | 10,000 @ 1 kHz, load 0.31                        | 10,000 |  9,999 |       1 |  4.7 µs |  58.5 µs | 119.1 µs | 705.7 µs |  70.6 µs |

Other checks, all on the final simplified build unless noted:

- **Load / unload:** 100 out of 100 clean `insmod` / `rmmod` cycles.
- **Bad ioctl:** unknown command returns `ENOTTY` (errno 25).
- **Double open:** two readers at once both get a valid snapshot.
- **rmmod while open:** refused, module is in use.
- **Reboot:** DT node and device come back after reboot.
- **Clean-room build:** 1,000 / 1,000 edges from a fresh checkout (pre-simplification).
- **Style:** `checkpatch.pl` 0 errors, 0 warnings (458 + 10 lines). `W=1` and `-Wall -Wextra -O2` clean in project code.

## ⚙️ 6. Interface

- **Device:** `/dev/gpio_irq_lat` (miscdevice, one instance only).
- **`read()`:** returns one text snapshot — `count`, `dropped`, `stored`, `overflow`, `capacity`, `min_ns`, `median_ns`, `p95_ns`, `max_ns`, `mean_ns`. First read (or `*ppos == 0`) takes the snapshot.
- **`ioctl(GIL_RESET)`:** clears the counters and stored samples. Any other command returns `-ENOTTY`.
- **Capacity:** 10,000 samples (80 KB). Past that, `count` and `overflow` keep counting, `stored` stays at 10,000.

## ⚠️ 7. Limitations & Open Unknowns

1. **What is measured:** hard-IRQ timestamp → threaded-handler start, inside the kernel. Not true pin-edge to handler latency — that needs a shared external timestamp or a scope.
2. **Dropped edges:** under `IRQF_ONESHOT`, edges that arrive while the line is masked can be merged or dropped before the hard handler runs. Edges that arrive while a sample is still pending count as `dropped` and do not overwrite the timestamp. Seen: `dropped=3` in Run 3 with a 6.38 ms spike, `dropped=1` in the 1 kHz soak. The exact cause of the 6.38 ms spike was not traced.
3. **Loaded median is lower, and I do not know why:** median was 5.2 µs under load and 88–356 µs unloaded. C-states, clock speed, and preemption are possible reasons. None of them were logged, so this is a guess, not a finding.
4. **PA6 did not work, root cause unknown:** the first STM32 wiring used PA6 and got 0 edges. Moving to PA8 fixed it. The PA6 problem was not isolated — this is a workaround, not a fix.
5. **One instance only:** the miscdevice name is fixed. A second DT node with the same compatible string would fail to register.
6. **L4T 4.9 only:** written for Jetson Nano L4T R32.7.6 (`4.9.337-tegra`), not mainline Linux.

### Why `evidence/` is not in this repo

The raw capture files were kept out on purpose. Terminal output leaks personal details — your username, hostname, home folder path, and the exact DTB filename on your board. If you ever share captures, scrub them first:

- Replace your username and hostname with generic names (`user`, `jetson-nano`).
- Replace `/home/<you>/...` with `~/...`.
- Replace the real DTB filename with `<active-dtb>.dtb`.
- Delete SHA-256 hashes of boot files — they fingerprint your board's files.
- Delete `.env` entirely. It is gitignored for a reason. Only `.env.example` (with placeholders, no real values) belongs in the repo.

The numbers in section 5 are the results. The captures are proof for yourself, not something to publish with your username in every line.

## 🎓 8. Skills Demonstrated

- Linux kernel modules, platform drivers, device tree overlays
- Threaded IRQs, hard vs threaded context, `ktime` latency measurement
- `miscdevice`, `copy_to_user` path via `simple_read_from_buffer`, `ioctl`
- Locking: spinlock in IRQ context, mutex in process context, lock ordering
- `kref` lifetime handling for unbind-while-open
- Userspace C: `open` / `read` / `ioctl`, device files
- STM32 bare-metal stimulus: TIM2, GPIO, USART2
- Measurement discipline: 10,000-sample runs, repeat runs, loaded vs idle, honest limits
