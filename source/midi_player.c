#define _DEFAULT_SOURCE

#include <alsa/asoundlib.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_SERIAL_PORT "/dev/ttyACM0"
#define MIDI_EXIT_CMD       0xFF
#define MIDI_MSG_SIZE       3
#define FLUIDSYNTH_WAIT_MS  5000
#define POLL_INTERVAL_MS    100

static volatile sig_atomic_t should_exit = 0;

static const char* const DEFAULT_SOUNDFONTS[] = {
    "/usr/share/sounds/sf2/default-GM.sf2",
    "/usr/share/sounds/sf2/FluidR3_GM.sf2",
    "/usr/share/sounds/sf2/TimGM6mb.sf2",
    "/usr/share/soundfonts/default.sf2",
    "/usr/share/soundfonts/FluidR3_GM.sf2",
    NULL
};

static const char* const NOTE_NAMES[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

static void handle_signal(int sig) {
    (void)sig;
    should_exit = 1;
}

static void print_usage(const char* prog) {
    fprintf(stderr,
            "Usage: %s [options] [soundfont.sf2]\n"
            "\n"
            "Options:\n"
            "  -p <device>   Serial port device (default: %s)\n"
            "  -a <driver>   FluidSynth audio driver (e.g. pipewire, pulseaudio, alsa)\n"
            "  -q            Quiet mode (do not print note events)\n"
            "  -h            Show this help message\n",
            prog, DEFAULT_SERIAL_PORT);
}

static const char* resolve_soundfont(const char* user_path) {
    if (user_path != NULL) {
        if (access(user_path, R_OK) == 0) {
            return user_path;
        }
        fprintf(stderr, "Error: cannot read SoundFont '%s': %s\n",
                user_path, strerror(errno));
        return NULL;
    }

    for (size_t i = 0; DEFAULT_SOUNDFONTS[i] != NULL; ++i) {
        if (access(DEFAULT_SOUNDFONTS[i], R_OK) == 0) {
            return DEFAULT_SOUNDFONTS[i];
        }
    }

    fprintf(stderr,
            "Error: no default SoundFont found.\n"
            "Install a system SoundFont (e.g. 'sudo apt-get install fluid-soundfont-gm')\n"
            "or pass a .sf2 file path on the command line.\n");
    return NULL;
}

static int configure_serial_port(const char* port_name) {
    int fd = open(port_name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "Error: unable to open serial port '%s': %s\n",
                port_name, strerror(errno));
        return -1;
    }

    struct termios options;
    memset(&options, 0, sizeof(options));
    if (tcgetattr(fd, &options) < 0) {
        fprintf(stderr, "Error: tcgetattr failed on '%s': %s\n",
                port_name, strerror(errno));
        close(fd);
        return -1;
    }

    cfmakeraw(&options);
    cfsetispeed(&options, B38400);
    cfsetospeed(&options, B38400);

    options.c_cflag |= (CLOCAL | CREAD);
    options.c_cflag &= ~(PARENB | PARODD | CSTOPB | CSIZE | CRTSCTS);
    options.c_cflag |= CS8;

    options.c_cc[VMIN] = 1;
    options.c_cc[VTIME] = 0;

    tcflush(fd, TCIFLUSH);
    if (tcsetattr(fd, TCSANOW, &options) < 0) {
        fprintf(stderr, "Error: tcsetattr failed on '%s': %s\n",
                port_name, strerror(errno));
        close(fd);
        return -1;
    }

    return fd;
}

static pid_t start_fluidsynth(const char* soundfont,
                              const char* audio_driver,
                              const char* port_name,
                              int* out_stdin_fd) {
    int stdin_pipe[2];
    if (pipe(stdin_pipe) < 0) {
        perror("Error: pipe() failed");
        return -1;
    }
    fcntl(stdin_pipe[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        perror("Error: fork() failed");
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        /* Place FluidSynth in its own process group so Ctrl+C is handled cleanly by parent */
        setpgid(0, 0);

        /* Keep FluidSynth alive via stdin pipe without opening any TCP server socket */
        close(stdin_pipe[1]);
        dup2(stdin_pipe[0], STDIN_FILENO);
        if (stdin_pipe[0] > STDERR_FILENO) {
            close(stdin_pipe[0]);
        }

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }

        const char* args[16];
        int i = 0;
        args[i++] = "fluidsynth";
        args[i++] = "-q";
        args[i++] = "-m";
        args[i++] = "alsa_seq";
        args[i++] = "-p";
        args[i++] = port_name;
        if (audio_driver != NULL) {
            args[i++] = "-a";
            args[i++] = audio_driver;
        }
        args[i++] = "--";
        args[i++] = soundfont;
        args[i++] = NULL;

        execvp("fluidsynth", (char* const*)args);
        perror("Error: failed to launch fluidsynth");
        _exit(127);
    }

    close(stdin_pipe[0]);
    *out_stdin_fd = stdin_pipe[1];
    return pid;
}

static bool find_seq_input_port(snd_seq_t* seq,
                                const char* target_name,
                                int* out_client,
                                int* out_port) {
    snd_seq_client_info_t* cinfo = NULL;
    snd_seq_port_info_t* pinfo = NULL;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);

    snd_seq_client_info_set_client(cinfo, -1);
    while (snd_seq_query_next_client(seq, cinfo) >= 0) {
        int client = snd_seq_client_info_get_client(cinfo);
        const char* cname = snd_seq_client_info_get_name(cinfo);

        snd_seq_port_info_set_client(pinfo, client);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(seq, pinfo) >= 0) {
            unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            unsigned int want = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
            if ((caps & want) != want) {
                continue;
            }
            const char* pname = snd_seq_port_info_get_name(pinfo);
            if ((cname != NULL && strcmp(cname, target_name) == 0) ||
                (pname != NULL && strcmp(pname, target_name) == 0)) {
                *out_client = client;
                *out_port = snd_seq_port_info_get_port(pinfo);
                return true;
            }
        }
    }
    return false;
}

static bool wait_and_connect_fluidsynth(snd_seq_t* seq,
                                        int out_port,
                                        pid_t* fs_pid,
                                        const char* port_name) {
    struct timespec step = { 0, POLL_INTERVAL_MS * 1000000L };
    int max_attempts = FLUIDSYNTH_WAIT_MS / POLL_INTERVAL_MS;

    for (int attempt = 0; attempt < max_attempts && !should_exit; ++attempt) {
        int status = 0;
        pid_t exited = waitpid(*fs_pid, &status, WNOHANG);
        if (exited == *fs_pid) {
            *fs_pid = -1;
            fprintf(stderr, "Error: FluidSynth exited unexpectedly during startup.\n");
            return false;
        }

        int dest_client = -1;
        int dest_port = -1;
        if (find_seq_input_port(seq, port_name, &dest_client, &dest_port)) {
            int err = snd_seq_connect_to(seq, out_port, dest_client, dest_port);
            if (err < 0) {
                fprintf(stderr, "Error: failed to connect ALSA MIDI port to %d:%d: %s\n",
                        dest_client, dest_port, snd_strerror(err));
                return false;
            }
            return true;
        }

        nanosleep(&step, NULL);
    }

    if (!should_exit) {
        fprintf(stderr, "Error: timed out waiting for FluidSynth ALSA MIDI port '%s'.\n",
                port_name);
    }
    return false;
}

static void send_midi_event(snd_seq_t* seq,
                            int out_port,
                            const uint8_t msg[MIDI_MSG_SIZE],
                            bool quiet) {
    uint8_t type = msg[0] & 0xF0;
    uint8_t channel = msg[0] & 0x0F;
    uint8_t note = msg[1];
    uint8_t velocity = msg[2];

    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, out_port);
    snd_seq_ev_set_subs(&ev);
    snd_seq_ev_set_direct(&ev);

    char note_label[8];
    snprintf(note_label, sizeof(note_label), "%s%d",
             NOTE_NAMES[note % 12], (int)(note / 12) - 1);

    if (type == 0x90 && velocity > 0) {
        snd_seq_ev_set_noteon(&ev, channel, note, velocity);
        if (!quiet) {
            printf("Note ON:  %-3s (%u) vel=%u\n", note_label, note, velocity);
            fflush(stdout);
        }
    } else if (type == 0x80 || (type == 0x90 && velocity == 0)) {
        snd_seq_ev_set_noteoff(&ev, channel, note, velocity);
        if (!quiet) {
            printf("Note OFF: %-3s (%u)\n", note_label, note);
            fflush(stdout);
        }
    } else {
        return;
    }

    int err = snd_seq_event_output_direct(seq, &ev);
    if (err < 0) {
        fprintf(stderr, "Warning: failed to send MIDI event: %s\n", snd_strerror(err));
    }
}

int main(int argc, char* argv[]) {
    const char* serial_port = DEFAULT_SERIAL_PORT;
    const char* audio_driver = NULL;
    bool quiet = false;

    int opt;
    while ((opt = getopt(argc, argv, "p:a:qh")) != -1) {
        switch (opt) {
            case 'p':
                serial_port = optarg;
                break;
            case 'a':
                audio_driver = optarg;
                break;
            case 'q':
                quiet = true;
                break;
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                return 1;
        }
    }

    const char* user_sf = (optind < argc) ? argv[optind] : NULL;
    if (optind + 1 < argc) {
        fprintf(stderr, "Error: too many positional arguments.\n");
        print_usage(argv[0]);
        return 1;
    }

    const char* soundfont = resolve_soundfont(user_sf);
    if (soundfont == NULL) {
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Do not set SA_RESTART so blocking syscalls return EINTR */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int exit_code = 1;
    int serial_fd = -1;
    int fs_stdin_fd = -1;
    snd_seq_t* seq = NULL;
    int out_port = -1;
    pid_t fluidsynth_pid = -1;

    serial_fd = configure_serial_port(serial_port);
    if (serial_fd < 0) {
        goto cleanup;
    }

    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, 0) < 0) {
        fprintf(stderr, "Error: failed to open ALSA sequencer.\n");
        goto cleanup;
    }
    snd_seq_set_client_name(seq, "Arduino MIDI Keyboard");

    out_port = snd_seq_create_simple_port(
        seq,
        "MIDI Out",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (out_port < 0) {
        fprintf(stderr, "Error: failed to create ALSA sequencer output port.\n");
        goto cleanup;
    }

    char fs_port_name[64];
    snprintf(fs_port_name, sizeof(fs_port_name), "ArduinoMIDI-%ld", (long)getpid());

    printf("SoundFont:   %s\n", soundfont);
    printf("Serial port: %s\n", serial_port);
    fflush(stdout);

    fluidsynth_pid = start_fluidsynth(soundfont, audio_driver, fs_port_name, &fs_stdin_fd);
    if (fluidsynth_pid < 0) {
        goto cleanup;
    }

    if (!wait_and_connect_fluidsynth(seq, out_port, &fluidsynth_pid, fs_port_name)) {
        goto cleanup;
    }

    printf("Player ready! Press keys on the keyboard (Ctrl+C or pin 12 to exit).\n");
    fflush(stdout);

    uint8_t read_buf[64];
    uint8_t midi_msg[MIDI_MSG_SIZE];
    int msg_pos = 0;

    struct pollfd pfd;
    pfd.fd = serial_fd;
    pfd.events = POLLIN;

    exit_code = 0;
    while (!should_exit) {
        int ready = poll(&pfd, 1, POLL_INTERVAL_MS);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("Error: poll() failed");
            exit_code = 1;
            break;
        }
        if (ready == 0) {
            continue;
        }
        if (!(pfd.revents & POLLIN)) {
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                fprintf(stderr, "Serial device disconnected.\n");
                break;
            }
            continue;
        }

        ssize_t n = read(serial_fd, read_buf, sizeof(read_buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("Error: serial read failed");
            exit_code = 1;
            break;
        }
        if (n == 0) {
            fprintf(stderr, "Serial device closed.\n");
            break;
        }

        for (ssize_t i = 0; i < n; ++i) {
            uint8_t byte = read_buf[i];

            if (byte == MIDI_EXIT_CMD) {
                printf("Exit signal received from keyboard.\n");
                should_exit = 1;
                break;
            }

            if (byte & 0x80) {
                /* Synchronize on valid 3-byte Note ON / Note OFF status bytes */
                uint8_t type = byte & 0xF0;
                if (type == 0x80 || type == 0x90) {
                    midi_msg[0] = byte;
                    msg_pos = 1;
                } else {
                    msg_pos = 0;
                }
            } else if (msg_pos > 0) {
                midi_msg[msg_pos++] = byte;
                if (msg_pos == MIDI_MSG_SIZE) {
                    send_midi_event(seq, out_port, midi_msg, quiet);
                    msg_pos = 0;
                }
            }
        }
    }

cleanup:
    if (serial_fd >= 0) {
        close(serial_fd);
    }
    if (seq != NULL) {
        snd_seq_close(seq);
    }
    if (fs_stdin_fd >= 0) {
        close(fs_stdin_fd);
    }
    if (fluidsynth_pid > 0) {
        kill(fluidsynth_pid, SIGTERM);
        waitpid(fluidsynth_pid, NULL, 0);
        printf("FluidSynth stopped.\n");
    }
    printf("Closed.\n");

    return exit_code;
}
