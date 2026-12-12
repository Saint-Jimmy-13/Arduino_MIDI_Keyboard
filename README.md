# Arduino MIDI Keyboard

A bare-metal **ATmega2560 (Arduino Mega 2560)** MIDI keyboard controller paired with a Linux ALSA/FluidSynth host synthesizer.

It reads 12 push buttons (a full chromatic octave from **C4** to **B4**) plus a dedicated exit button using AVR timer and UART interrupts, streams MIDI messages over USB-serial at `38400` baud, and plays real-time audio through **FluidSynth** via the **ALSA Sequencer API**.

![Breadboard piano keyboard wired to an Arduino Mega 2560](images/piano_keyboard.jpg)

---

## How It Works

1. **Firmware ([source/keyboard_listener.c](source/keyboard_listener.c)):**
   - Configures 12 note pins (`PORTA0–7`, `PORTC0–3`) and an exit pin (`PORTB6`) as active-low inputs with internal pull-up resistors enabled (no external resistors required).
   - Uses `Timer0` in CTC mode (~5 ms tick) with two-sample software debouncing (~10 ms) to detect clean press/release edges.
   - Transmits 3-byte MIDI `Note ON` (`0x90`) / `Note OFF` (`0x80`) messages (or single-byte `0xFF` on exit) asynchronously via `USART0` using a lock-free TX ring buffer and `USART0_UDRE_vect`.
2. **Host Player ([source/midi_player.c](source/midi_player.c)):**
   - Opens the serial port in raw mode (`38400` 8N1) and synchronizes incoming MIDI frames on status bytes.
   - Launches **FluidSynth** headlessly in ALSA sequencer mode and automatically discovers and connects to its MIDI input port via `libasound` (`snd_seq_*`)—no manual `aconnect` required.
   - Forwards Note ON/OFF events in real time and shuts down cleanly on `Ctrl+C`, `SIGTERM`, serial disconnect, or the hardware exit button.

---

## Hardware & Pinout

- **Board:** Arduino Mega 2560 (ATmega2560 @ 16 MHz)
- **Components:** Breadboard, 12 push buttons (plus optional exit button), jumper wires

Connect each button between its digital pin and **GND** (internal pull-up resistors are enabled in firmware):

| Note | MIDI Note | AVR Port | Arduino Mega Pin |
| :--- | :---: | :---: | :---: |
| C4 (Middle C) | 60 | `PA0` | 22 |
| C#4 | 61 | `PA1` | 23 |
| D4 | 62 | `PA2` | 24 |
| D#4 | 63 | `PA3` | 25 |
| E4 | 64 | `PA4` | 26 |
| F4 | 65 | `PA5` | 27 |
| F#4 | 66 | `PA6` | 28 |
| G4 | 67 | `PA7` | 29 |
| G#4 | 68 | `PC0` | 37 |
| A4 | 69 | `PC1` | 36 |
| A#4 | 70 | `PC2` | 35 |
| B4 | 71 | `PC3` | 34 |
| **Exit player** | `0xFF` | `PB6` | **12** |

---

## Prerequisites (Debian / Ubuntu)

Install the AVR toolchain, ALSA development library, FluidSynth, and a General MIDI SoundFont:

```bash
sudo apt-get update
sudo apt-get install build-essential gcc-avr avr-libc avrdude \
                     libasound2-dev fluidsynth fluid-soundfont-gm
```

Grant your user access to USB serial ports (log out and back in for the group change to take effect):

```bash
sudo usermod -aG dialout "$USER"
```

---

## Build, Flash & Run

Run all commands from the repository root.

### 1. Build firmware and host player

```bash
make
```

Or build individually with `make firmware` and `make player`.

### 2. Flash the Arduino Mega 2560

```bash
make flash
```

If your board is on a different serial port, override `PORT`:

```bash
make flash PORT=/dev/ttyACM1
```

### 3. Start the MIDI player

Using the system default General MIDI SoundFont:

```bash
./source/midi_player
```

Or with a custom SoundFont (`.sf2`) and/or serial port / audio driver:

```bash
./source/midi_player [options] [path/to/soundfont.sf2]
```

Options:
- `-p <device>` — Serial port path (default: `/dev/ttyACM0`)
- `-a <driver>` — FluidSynth audio driver (e.g. `pipewire`, `pulseaudio`, `alsa`; auto-detected by default)
- `-q` — Quiet mode (suppress console note logs)
- `-h` — Show usage help

Press `Ctrl+C` or connect **pin 12** to **GND** to stop the player cleanly.

### Clean build artifacts

```bash
make clean
```

---

## License

This project is licensed under the MIT License — see [LICENSE](LICENSE) for details.
