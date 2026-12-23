#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "protocol.h"

#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

typedef enum {
    BLOCK_NONE = 0,
    BLOCK_LOCAL_MAP,
    BLOCK_GLOBAL_MAP,
    BLOCK_USERS_LIST,
    BLOCK_GAME_OVER
} BlockType;

typedef struct {
    int sockfd;
    BlockType in_block;
    int rank_counter;
    bool stdin_open;
    bool waiting_bye;
    bool prompt_visible;
} ClientState;

static volatile sig_atomic_t g_stop = 0;

/* =========================================================================
 * Segnali e helper di visualizzazione / parsing
 * ========================================================================= */

static void handle_stop_signal(int signo) {
    (void)signo;
    g_stop = 1;
}

static void print_help(void) {
    printf("\nComandi disponibili:\n");
    printf("  REGISTER <nick> <pass>  (alias: reg)   Registra un nuovo account\n");
    printf("  LOGIN <nick> <pass>                    Entra nella partita\n");
    printf("  MOVE <W|A|S|D>          (alias: m)     Comando esplicito di protocollo\n");
    printf("  LOCAL                   (alias: l)     Mostra la vista locale 5x5\n");
    printf("  GLOBAL                  (alias: g)     Mostra la mappa globale scoperta\n");
    printf("  USERS                   (alias: u)     Elenca i giocatori connessi\n");
    printf("  HELP                    (alias: h, ?)  Mostra questo aiuto\n");
    printf("  QUIT                    (alias: q)     Esce dal gioco\n");
    printf("\nLegenda mappa:\n");
    printf("  %c = Muro   %c = Cella libera   %c = Oggetto   %c = Uscita\n",
           TILE_WALL, TILE_EMPTY, TILE_OBJECT, TILE_EXIT);
    printf("  %c = Tu     %c = Altro giocatore   %c = Non ancora scoperto\n\n",
           TILE_SELF, TILE_OTHER_PLAYER, TILE_UNKNOWN);
}

static void print_prompt(ClientState *st) {
    if (st->in_block == BLOCK_NONE && st->stdin_open && !st->waiting_bye &&
        !st->prompt_visible) {
        fputs("> ", stdout);
        fflush(stdout);
        st->prompt_visible = true;
    }
}

static void ensure_fresh_line(ClientState *st) {
    if (st->prompt_visible) {
        putchar('\n');
        st->prompt_visible = false;
    }
}

/* Estrae <tag> [<code>] [<dettagli>] in modo sicuro senza quirks di sscanf %n */
static void split_server_msg(const char *line,
                             char *tag, size_t tag_sz,
                             char *code, size_t code_sz,
                             const char **detail_out) {
    const char *p = line;
    size_t i = 0;

    while (*p && isspace((unsigned char)*p)) p++;
    while (*p && !isspace((unsigned char)*p) && i + 1 < tag_sz) {
        tag[i++] = *p++;
    }
    tag[i] = '\0';
    while (*p && !isspace((unsigned char)*p)) p++;

    while (*p && isspace((unsigned char)*p)) p++;
    i = 0;
    while (*p && !isspace((unsigned char)*p) && i + 1 < code_sz) {
        code[i++] = *p++;
    }
    code[i] = '\0';
    while (*p && !isspace((unsigned char)*p)) p++;

    while (*p && isspace((unsigned char)*p)) p++;
    *detail_out = p;
}

static void print_map_row(const char *row) {
    fputs("  ", stdout);
    for (size_t i = 0; row[i] != '\0'; i++) {
        putchar(row[i]);
        if (row[i + 1] != '\0') putchar(' ');
    }
    putchar('\n');
}

/* =========================================================================
 * Gestione messaggi ricevuti dal server (sincroni e push asincroni)
 * Ritorna false quando il client deve chiudere la sessione.
 * ========================================================================= */

static bool handle_server_line(ClientState *st, const char *line) {
    /* Dentro un blocco multi-riga: stampa finche' non arriva "END" */
    if (st->in_block != BLOCK_NONE) {
        if (strcmp(line, "END") == 0) {
            BlockType finished = st->in_block;
            st->in_block = BLOCK_NONE;
            putchar('\n');
            if (finished == BLOCK_GAME_OVER) {
                printf("Partita conclusa. Digita QUIT per uscire (o USERS/GLOBAL per rivedere).\n");
            }
            fflush(stdout);
            return true;
        }

        switch (st->in_block) {
            case BLOCK_LOCAL_MAP:
            case BLOCK_GLOBAL_MAP:
                print_map_row(line);
                break;

            case BLOCK_USERS_LIST: {
                char nick[PROTO_MAX_NICK];
                char pstate[16];
                int score = 0;
                if (sscanf(line, "%31s %d %15s", nick, &score, pstate) == 3) {
                    const char *label = (strcmp(pstate, "EXITED") == 0)
                                            ? "USCITO"
                                            : "IN GIOCO";
                    printf("  - %-16s | Oggetti: %2d | %s\n", nick, score, label);
                } else {
                    printf("  %s\n", line);
                }
                break;
            }

            case BLOCK_GAME_OVER: {
                char nick[PROTO_MAX_NICK];
                char pstate[16];
                int score = 0;
                st->rank_counter++;
                if (sscanf(line, "%31s %d %15s", nick, &score, pstate) == 3) {
                    const char *label = (strcmp(pstate, "EXITED") == 0)
                                            ? "USCITO"
                                            : "IN GIOCO";
                    printf("  %2d. %-16s | Oggetti: %2d | %s\n",
                           st->rank_counter, nick, score, label);
                } else {
                    printf("  %s\n", line);
                }
                break;
            }

            case BLOCK_NONE:
                break;
        }
        fflush(stdout);
        return true;
    }

    /* Messaggio fuori blocco: intestazione singola o apertura nuovo blocco */
    if (line[0] == '\0') return true;

    ensure_fresh_line(st);

    if (strncmp(line, "LOCAL_MAP ", 10) == 0) {
        int rows = 0, cols = 0, r = 0, c = 0, score = 0;
        if (sscanf(line, "LOCAL_MAP %d %d %d %d %d",
                   &rows, &cols, &r, &c, &score) == 5) {
            printf("=== MAPPA LOCALE %dx%d | Pos: (%d, %d) | Oggetti: %d ===\n",
                   rows, cols, r, c, score);
        } else {
            printf("=== MAPPA LOCALE ===\n");
        }
        st->in_block = BLOCK_LOCAL_MAP;
        fflush(stdout);
        return true;
    }

    if (strncmp(line, "GLOBAL_MAP ", 11) == 0) {
        int rows = 0, cols = 0, rem = 0;
        if (sscanf(line, "GLOBAL_MAP %d %d %d", &rows, &cols, &rem) == 3) {
            printf("=== MAPPA GLOBALE %dx%d | Tempo residuo: %d s ===\n",
                   rows, cols, rem);
        } else {
            printf("=== MAPPA GLOBALE ===\n");
        }
        st->in_block = BLOCK_GLOBAL_MAP;
        fflush(stdout);
        return true;
    }

    if (strncmp(line, "USERS_LIST ", 11) == 0) {
        int count = 0;
        sscanf(line, "USERS_LIST %d", &count);
        printf("=== GIOCATORI CONNESSI (%d) ===\n", count);
        st->in_block = BLOCK_USERS_LIST;
        fflush(stdout);
        return true;
    }

    if (strncmp(line, "GAME_OVER ", 10) == 0) {
        char reason[32] = {0};
        char winner[PROTO_MAX_NICK] = {0};
        int score = 0;
        if (sscanf(line, "GAME_OVER %31s %31s %d", reason, winner, &score) == 3) {
            const char *reason_it = (strcmp(reason, "ALL_EXITED") == 0)
                                        ? "tutti i giocatori sono usciti"
                                        : "tempo scaduto";
            printf("\n========================================\n");
            printf("  FINE PARTITA (%s)\n", reason_it);
            if (strcmp(winner, "DRAW") == 0) {
                printf("  Vincitore: PAREGGIO (miglior punteggio: %d oggetti)\n", score);
            } else if (strcmp(winner, "NONE") == 0) {
                printf("  Vincitore: nessuno\n");
            } else {
                printf("  Vincitore: %s (%d oggetti)\n", winner, score);
            }
            printf("========================================\n");
            printf("Classifica finale:\n");
        } else {
            printf("=== FINE PARTITA ===\n");
        }
        st->in_block = BLOCK_GAME_OVER;
        st->rank_counter = 0;
        fflush(stdout);
        return true;
    }

    char tag[32], code[32];
    const char *detail = "";
    split_server_msg(line, tag, sizeof(tag), code, sizeof(code), &detail);

    if (strcmp(tag, "OK") == 0) {
        printf("[OK] %s\n", (*detail != '\0') ? detail : code);
        fflush(stdout);
        if (strcmp(code, "BYE") == 0) {
            return false;
        }
        return true;
    }

    if (strcmp(tag, "ERR") == 0) {
        printf("[ERRORE %s] %s\n", code, detail);
        fflush(stdout);
        return true;
    }

    if (strcmp(tag, "EVENT") == 0) {
        printf(">>> %s\n", (*detail != '\0') ? detail : code);
        fflush(stdout);
        return true;
    }

    /* Fallback generico per eventuali altri messaggi testuali */
    printf("[SERVER] %s\n", line);
    fflush(stdout);
    return true;
}

/* =========================================================================
 * Gestione comandi digitati dall'utente
 * Ritorna false in caso di errore di invio sul socket.
 * ========================================================================= */

static bool send_protocol_line(int sockfd, const char *payload) {
    size_t len = strlen(payload);
    if (proto_send_all(sockfd, payload, len) < 0) {
        fprintf(stderr, "Errore: invio verso il server fallito (%s).\n",
                strerror(errno));
        return false;
    }
    return true;
}

static bool handle_user_line(ClientState *st, char *line) {
    /* L'utente ha premuto Invio: il cursore e' gia' sulla riga successiva */
    st->prompt_visible = false;

    /* Rimuove spazi iniziali e finali */
    char *start = line;
    while (*start && isspace((unsigned char)*start)) start++;

    size_t len = strlen(start);
    while (len > 0 && isspace((unsigned char)start[len - 1])) {
        start[--len] = '\0';
    }
    if (len == 0) return true;

    /* Estrae il primo token (comando) e il resto degli argomenti */
    char cmd[32] = {0};
    const char *p = start;
    size_t i = 0;
    while (*p && !isspace((unsigned char)*p) && i + 1 < sizeof(cmd)) {
        cmd[i++] = (char)toupper((unsigned char)*p++);
    }
    cmd[i] = '\0';
    while (*p && !isspace((unsigned char)*p)) p++;
    while (*p && isspace((unsigned char)*p)) p++;
    const char *rest = p;

    if (strcmp(cmd, "HELP") == 0 || strcmp(cmd, "H") == 0 || strcmp(cmd, "?") == 0) {
        print_help();
        return true;
    }

    char out[PROTO_MAX_LINE];
    int written = 0;

    if ((strcmp(cmd, "W") == 0 || strcmp(cmd, "A") == 0 ||
         strcmp(cmd, "S") == 0 || strcmp(cmd, "D") == 0) && *rest == '\0') {
        written = snprintf(out, sizeof(out), "MOVE %s\n", cmd);
    } else if (strcmp(cmd, "M") == 0) {
        written = snprintf(out, sizeof(out), "MOVE %s\n", rest);
    } else if (strcmp(cmd, "L") == 0 && *rest == '\0') {
        written = snprintf(out, sizeof(out), "LOCAL\n");
    } else if (strcmp(cmd, "G") == 0 && *rest == '\0') {
        written = snprintf(out, sizeof(out), "GLOBAL\n");
    } else if (strcmp(cmd, "U") == 0 && *rest == '\0') {
        written = snprintf(out, sizeof(out), "USERS\n");
    } else if ((strcmp(cmd, "Q") == 0 || strcmp(cmd, "EXIT") == 0 ||
                strcmp(cmd, "QUIT") == 0) && *rest == '\0') {
        st->waiting_bye = true;
        written = snprintf(out, sizeof(out), "QUIT\n");
    } else if (strcmp(cmd, "REG") == 0) {
        written = snprintf(out, sizeof(out), "REGISTER %s\n", rest);
    } else {
        /* Inoltra il comando testuale cosi' com'e' (comodo anche per testare errori) */
        written = snprintf(out, sizeof(out), "%s\n", start);
    }

    if (written < 0 || (size_t)written >= sizeof(out)) {
        printf("[CLIENT] Comando troppo lungo.\n");
        return true;
    }

    return send_protocol_line(st->sockfd, out);
}

/* =========================================================================
 * Connessione TCP con getaddrinfo() (hostname, IPv4 e IPv6)
 * ========================================================================= */

static int connect_to_server(const char *host, const char *port_str) {
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    int gai_rc = getaddrinfo(host, port_str, &hints, &res);
    if (gai_rc != 0) {
        fprintf(stderr, "Errore risoluzione host '%s': %s\n",
                host, gai_strerror(gai_rc));
        return -1;
    }

    int sockfd = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;

        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            sockfd = fd;
            break;
        }
        close(fd);
    }

    freeaddrinfo(res);
    if (sockfd < 0) {
        fprintf(stderr, "Errore: impossibile connettersi a %s:%s (%s).\n",
                host, port_str, strerror(errno));
    }
    return sockfd;
}

static bool is_valid_port(const char *s) {
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    return (errno == 0 && end && *end == '\0' && v >= 1 && v <= 65535);
}

/* =========================================================================
 * Main: connessione e loop event-driven con select()
 * ========================================================================= */

int main(int argc, char *argv[]) {
    if (argc != 3) {
        fprintf(stderr, "Uso: %s <host_o_ip> <porta>\n", argv[0]);
        return EXIT_FAILURE;
    }

    const char *host = argv[1];
    const char *port_str = argv[2];
    if (!is_valid_port(port_str)) {
        fprintf(stderr, "Errore: porta '%s' non valida (1-65535).\n", port_str);
        return EXIT_FAILURE;
    }

    /* Ignora SIGPIPE per gestire in sicurezza cadute improvvise del server */
    struct sigaction sa_pipe;
    memset(&sa_pipe, 0, sizeof(sa_pipe));
    sa_pipe.sa_handler = SIG_IGN;
    sigemptyset(&sa_pipe.sa_mask);
    if (sigaction(SIGPIPE, &sa_pipe, NULL) < 0) {
        perror("sigaction(SIGPIPE)");
        return EXIT_FAILURE;
    }

    /* Intercetta SIGINT/SIGTERM senza SA_RESTART per uscire da select() */
    struct sigaction sa_stop;
    memset(&sa_stop, 0, sizeof(sa_stop));
    sa_stop.sa_handler = handle_stop_signal;
    sigemptyset(&sa_stop.sa_mask);
    sa_stop.sa_flags = 0;
    if (sigaction(SIGINT, &sa_stop, NULL) < 0 ||
        sigaction(SIGTERM, &sa_stop, NULL) < 0) {
        perror("sigaction(SIGINT/SIGTERM)");
        return EXIT_FAILURE;
    }

    int sockfd = connect_to_server(host, port_str);
    if (sockfd < 0) {
        return EXIT_FAILURE;
    }

    if (sockfd >= FD_SETSIZE || STDIN_FILENO >= FD_SETSIZE) {
        fprintf(stderr, "Errore: descrittore fuori dai limiti di FD_SETSIZE.\n");
        close(sockfd);
        return EXIT_FAILURE;
    }

    printf("Connesso a %s:%s. Digita HELP per la lista dei comandi.\n",
           host, port_str);
    fflush(stdout);

    ClientState st;
    memset(&st, 0, sizeof(st));
    st.sockfd = sockfd;
    st.in_block = BLOCK_NONE;
    st.stdin_open = true;

    char line[PROTO_MAX_LINE];
    bool running = true;

    while (running && !g_stop) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sockfd, &rfds);
        int maxfd = sockfd;

        if (st.stdin_open && !st.waiting_bye) {
            FD_SET(STDIN_FILENO, &rfds);
            if (STDIN_FILENO > maxfd) maxfd = STDIN_FILENO;
        }

        int ready = select(maxfd + 1, &rfds, NULL, NULL, NULL);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        /* 1. Messaggio (sincrono o push asincrono) dal server */
        if (FD_ISSET(sockfd, &rfds)) {
            ssize_t n = proto_recv_line(sockfd, line, sizeof(line));
            if (n == 0) {
                ensure_fresh_line(&st);
                if (!st.waiting_bye) {
                    printf("Connessione chiusa dal server.\n");
                }
                break;
            }
            if (n < 0) {
                if (errno == EMSGSIZE) {
                    ensure_fresh_line(&st);
                    printf("[CLIENT] Riga ricevuta dal server troppo lunga, ignorata.\n");
                    continue;
                }
                ensure_fresh_line(&st);
                fprintf(stderr, "Errore lettura dal server: %s\n", strerror(errno));
                break;
            }

            if (!handle_server_line(&st, line)) {
                running = false;
                continue;
            }
        }

        /* 2. Input dell'utente da tastiera / pipe */
        if (st.stdin_open && !st.waiting_bye && FD_ISSET(STDIN_FILENO, &rfds)) {
            ssize_t n = proto_recv_line(STDIN_FILENO, line, sizeof(line));
            if (n == 0) {
                /* EOF su stdin (es. Ctrl+D o fine input da pipe): chiusura ordinata */
                st.stdin_open = false;
                st.prompt_visible = false;
                st.waiting_bye = true;
                if (!send_protocol_line(sockfd, "QUIT\n")) {
                    break;
                }
                continue;
            }
            if (n < 0) {
                if (errno == EMSGSIZE) {
                    st.prompt_visible = false;
                    printf("[CLIENT] Comando troppo lungo (max %d byte).\n",
                           PROTO_MAX_LINE - 1);
                    print_prompt(&st);
                    continue;
                }
                break;
            }

            if (!handle_user_line(&st, line)) {
                break;
            }
        }

        print_prompt(&st);
    }

    if (g_stop) {
        ensure_fresh_line(&st);
        if (!st.waiting_bye) {
            (void)proto_send_all(sockfd, "QUIT\n", 5);
        }
        printf("Chiusura client.\n");
    }

    close(sockfd);
    return EXIT_SUCCESS;
}