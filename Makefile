# Arduino MIDI Keyboard (ATmega2560 + Linux ALSA / FluidSynth)

# Host compiler settings
CC          := gcc
CFLAGS      := -Wall -Wextra -Wpedantic -std=c11 -O2
LDFLAGS     := -lasound

# AVR toolchain settings (Arduino Mega 2560 / ATmega2560)
AVR_CC      := avr-gcc
AVR_OBJCOPY := avr-objcopy
AVR_SIZE    := avr-size
AVRDUDE     := avrdude

MCU         := atmega2560
F_CPU       := 16000000UL
AVR_CFLAGS  := -Wall -Wextra -Wpedantic -Wstrict-prototypes -std=gnu99 -O2 \
               -DF_CPU=$(F_CPU) -mmcu=$(MCU) -funsigned-char -funsigned-bitfields -fshort-enums

# Flashing settings (override via e.g. `make flash PORT=/dev/ttyUSB0`)
PORT        ?= /dev/ttyACM0
BOOT_BAUD   := 115200
PROGRAMMER  := wiring

SRC_DIR     := source
PLAYER_BIN  := $(SRC_DIR)/midi_player
FW_SRC      := $(SRC_DIR)/keyboard_listener.c
FW_ELF      := $(SRC_DIR)/keyboard_listener.elf
FW_HEX      := $(SRC_DIR)/keyboard_listener.hex

.PHONY: all firmware player flash clean

all: firmware player

firmware: $(FW_HEX)

$(FW_ELF): $(FW_SRC)
	$(AVR_CC) $(AVR_CFLAGS) -o $@ $<
	$(AVR_SIZE) $@

$(FW_HEX): $(FW_ELF)
	$(AVR_OBJCOPY) -O ihex -R .eeprom $< $@

flash: $(FW_HEX)
	$(AVRDUDE) -p m2560 -c $(PROGRAMMER) -P $(PORT) -b $(BOOT_BAUD) -D -U flash:w:$<:i

player: $(PLAYER_BIN)

$(PLAYER_BIN): $(SRC_DIR)/midi_player.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(PLAYER_BIN) $(FW_ELF) $(FW_HEX) $(SRC_DIR)/*.o
