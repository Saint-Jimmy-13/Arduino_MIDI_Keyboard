#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/sleep.h>
#include <stdint.h>

#define MIDI_BAUD       38400UL
#define MYUBRR          ((F_CPU / (16UL * MIDI_BAUD)) - 1UL)

#define NUM_NOTE_KEYS   12
#define EXIT_KEY_BIT    NUM_NOTE_KEYS

/* MIDI channel message status bytes (Channel 1) */
#define MIDI_NOTE_ON    0x90
#define MIDI_NOTE_OFF   0x80
#define MIDI_VELOCITY   127
#define BASE_MIDI_NOTE  60  /* Middle C (C4 in scientific pitch notation) */

/* Single-byte MIDI System Reset used to signal the host player to exit */
#define MIDI_EXIT_CMD   0xFF

/* Power-of-two TX ring buffer size (capacity = BUFFER_SIZE - 1 bytes) */
#define BUFFER_SIZE     64
#define BUFFER_MASK     (BUFFER_SIZE - 1)

static volatile uint8_t uart_buffer[BUFFER_SIZE];
static volatile uint8_t uart_head = 0;
static volatile uint8_t uart_tail = 0;

static volatile uint8_t scan_tick = 0;

static uint16_t prev_raw_state = 0;
static uint16_t debounced_state = 0;

/* Initialize USART0 for 38400 8N1 interrupt-driven transmission */
static void uart_init(void) {
    uint16_t ubrr = (uint16_t)MYUBRR;
    UBRR0H = (uint8_t)(ubrr >> 8);
    UBRR0L = (uint8_t)ubrr;
    UCSR0A = 0;
    UCSR0C = (1 << UCSZ01) | (1 << UCSZ00); /* 8 data bits, 1 stop bit, no parity */
    UCSR0B = (1 << TXEN0);                  /* Enable TX; UDRIE0 enabled on demand */
}

/* Return number of free byte slots in the TX ring buffer */
static uint8_t uart_free_space(void) {
    uint8_t head = uart_head;
    uint8_t tail = uart_tail;
    return (uint8_t)((tail - head - 1) & BUFFER_MASK);
}

/* Enqueue a single byte and enable the UART Data Register Empty interrupt */
static void uart_enqueue(uint8_t data) {
    uint8_t head = uart_head;
    uint8_t next_head = (uint8_t)((head + 1) & BUFFER_MASK);
    if (next_head != uart_tail) {
        uart_buffer[head] = data;
        uart_head = next_head;
        UCSR0B |= (1 << UDRIE0);
    }
}

/* Enqueue a complete 3-byte MIDI message atomically (never send partial frames) */
static void send_midi_note(uint8_t status, uint8_t note, uint8_t velocity) {
    if (uart_free_space() < 3) {
        return;
    }
    uart_enqueue(status);
    uart_enqueue(note);
    uart_enqueue(velocity);
}

/* Read all 12 note pins (PORTA0..7, PORTC0..3) and exit pin (PORTB6), active low */
static uint16_t read_raw_keys(void) {
    uint16_t raw = (uint16_t)(~PINA & 0xFF);
    raw |= ((uint16_t)(~PINC & 0x0F)) << 8;
    if ((PINB & (1 << PB6)) == 0) {
        raw |= (uint16_t)(1U << EXIT_KEY_BIT);
    }
    return raw;
}

/* Two-sample debounce (~10 ms at 5 ms scan rate) and MIDI event emission */
static void scan_keys(void) {
    uint16_t raw = read_raw_keys();

    /* Bits unchanged across two consecutive scans are considered stable */
    uint16_t stable = (uint16_t)~(raw ^ prev_raw_state);
    prev_raw_state = raw;

    uint16_t next_state = (debounced_state & (uint16_t)~stable) | (raw & stable);
    uint16_t changed = next_state ^ debounced_state;
    debounced_state = next_state;

    if (changed == 0) {
        return;
    }

    /* Emit Note ON/OFF for any note key whose debounced state changed */
    for (uint8_t key = 0; key < NUM_NOTE_KEYS; ++key) {
        uint16_t mask = (uint16_t)(1U << key);
        if (changed & mask) {
            uint8_t note = (uint8_t)(BASE_MIDI_NOTE + key);
            if (debounced_state & mask) {
                send_midi_note(MIDI_NOTE_ON, note, MIDI_VELOCITY);
            } else {
                send_midi_note(MIDI_NOTE_OFF, note, 0);
            }
        }
    }

    /* Emit a single exit command on the press (rising edge) of pin 12 */
    uint16_t exit_mask = (uint16_t)(1U << EXIT_KEY_BIT);
    if ((changed & exit_mask) && (debounced_state & exit_mask)) {
        uart_enqueue(MIDI_EXIT_CMD);
    }
}

/* Timer0 Compare Match A ISR: triggers a key scan every ~5 ms */
ISR(TIMER0_COMPA_vect) {
    scan_tick = 1;
}

/* UART Data Register Empty ISR: streams queued bytes to USART0 */
ISR(USART0_UDRE_vect) {
    uint8_t tail = uart_tail;
    if (tail != uart_head) {
        UDR0 = uart_buffer[tail];
        uart_tail = (uint8_t)((tail + 1) & BUFFER_MASK);
    } else {
        UCSR0B &= (uint8_t)~(1 << UDRIE0);
    }
}

/* Configure Timer0 in CTC mode for ~5 ms intervals at 16 MHz / 1024 prescaler */
static void timer_init(void) {
    TCCR0A = (1 << WGM01);
    OCR0A = 77;                         /* (77 + 1) * 1024 / 16e6 = 4.992 ms */
    TIMSK0 = (1 << OCIE0A);
    TCCR0B = (1 << CS02) | (1 << CS00); /* Prescaler 1024 */
}

int main(void) {
    /* Configure note pins (PORTA0..7 = pins 22..29, PORTC0..3 = pins 37..34) */
    DDRA = 0x00;
    PORTA = 0xFF;

    DDRC &= (uint8_t)~0x0F;
    PORTC |= 0x0F;

    /* Configure exit pin (PORTB6 = pin 12) */
    DDRB &= (uint8_t)~(1 << PB6);
    PORTB |= (1 << PB6);

    uart_init();
    timer_init();
    set_sleep_mode(SLEEP_MODE_IDLE);
    sei();

    for (;;) {
        if (scan_tick) {
            scan_tick = 0;
            scan_keys();
        }

        cli();
        if (!scan_tick) {
            sleep_enable();
            sei();
            sleep_cpu();
            sleep_disable();
        } else {
            sei();
        }
    }
}
