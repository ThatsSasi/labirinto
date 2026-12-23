#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "logger.h"
#include "maze.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define USERS_DB_FILE       "users.db"
#define DEFAULT_LOG_FILE    "server.log"
#define LISTEN_BACKLOG      64
#define SEND_TIMEOUT_SEC    3

/* Stato condiviso del server */
static GameState g_game;
static pthread_mutex_t g_auth_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_stop_cond  = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_workers_cond = PTHREAD_COND_INITIALIZER;

static int g_active_workers = 0;
static bool g_shutdown = false;           /* Protetto da g_game.game_mutex */
static volatile sig_atomic_t g_stop = 0;  /* Usato solo da main e signal handler */

typedef struct {
    int sockfd;
    struct sockaddr_storage addr;
    socklen_t addr_len;
} ClientConnArg;

/* =========================================================================
 * Gestione segnali e validazione credenziali
 * ========================================================================= */

static void handle_stop_signal(int signo) {
    int saved_errno = errno;
    (void)signo;
    g_stop = 1;
    errno = saved_errno;
}

static bool is_shutting_down(void) {
    pthread_mutex_lock(&g_game.game_mutex);
    bool s = g_shutdown;
    pthread_mutex_unlock(&g_game.game_mutex);
    return s;
}

/* Crea un thread con SIGINT/SIGTERM bloccati: i segnali arrivano sempre al main thread */
static int create_thread_masked(pthread_t *tid, void *(*fn)(void *), void *arg) {
    sigset_t set, oldset;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);

    pthread_sigmask(SIG_BLOCK, &set, &oldset);
    int rc = pthread_create(tid, NULL, fn, arg);
    pthread_sigmask(SIG_SETMASK, &oldset, NULL);
    return rc;
}

static bool is_valid_token(const char *s, size_t max_len, bool strict_alnum) {
    if (!s || s[0] == '\0') return false;
    size_t len = strlen(s);
    if (len >= max_len) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (strict_alnum) {
            if (!isalnum(c) && c != '_' && c != '-') return false;
        } else {
            if (!isgraph(c)) return false;
        }
    }
    return true;
}

/*
 * Registra un nuovo utente in USERS_DB_FILE.
 * Ritorna: 0 = ok, 1 = utente gia' esistente, -1 = errore I/O.
 */
static int auth_register(const char *nick, const char *pass) {
    pthread_mutex_lock(&g_auth_mutex);

    FILE *fp = fopen(USERS_DB_FILE, "r");
    if (fp) {
        char f_nick[PROTO_MAX_NICK];
        char f_pass[PROTO_MAX_PASS];
        while (fscanf(fp, "%31s %63s", f_nick, f_pass) == 2) {
            if (strcmp(f_nick, nick) == 0) {
                fclose(fp);
                pthread_mutex_unlock(&g_auth_mutex);
                return 1;
            }
        }
        fclose(fp);
    }

    fp = fopen(USERS_DB_FILE, "a");
    if (!fp) {
        pthread_mutex_unlock(&g_auth_mutex);
        return -1;
    }
    fprintf(fp, "%s %s\n", nick, pass);
    fflush(fp);
    fclose(fp);

    pthread_mutex_unlock(&g_auth_mutex);
    return 0;
}

/* Verifica nick/password su USERS_DB_FILE. Ritorna true se validi. */
static bool auth_verify(const char *nick, const char *pass) {
    pthread_mutex_lock(&g_auth_mutex);

    FILE *fp = fopen(USERS_DB_FILE, "r");
    if (!fp) {
        pthread_mutex_unlock(&g_auth_mutex);
        return false;
    }

    bool ok = false;
    char f_nick[PROTO_MAX_NICK];
    char f_pass[PROTO_MAX_PASS];
    while (fscanf(fp, "%31s %63s", f_nick, f_pass) == 2) {
        if (strcmp(f_nick, nick) == 0 && strcmp(f_pass, pass) == 0) {
            ok = true;
            break;
        }
    }

    fclose(fp);
    pthread_mutex_unlock(&g_auth_mutex);
    return ok;
}

/* =========================================================================
 * Helper di broadcast (da chiamare con g_game.game_mutex acquisito)
 * ========================================================================= */

static void broadcast_game_over_locked(void) {
    char *msg = game_format_game_over(&g_game);
    if (!msg) return;

    const char *reason = (g_game.status == GAME_ENDED_ALL_EXITED)
                             ? "ALL_EXITED"
                             : "TIMEOUT";
    log_msg("GAME_OVER motivo=%s", reason);

    for (Player *cur = g_game.players; cur; cur = cur->next) {
        if (cur->state != PLAYER_UNAUTH) {
            proto_send_locked(cur->sockfd, &cur->send_mutex, msg);
        }
    }
    free(msg);
}

static void broadcast_global_maps_locked(int remaining_sec) {
    for (Player *cur = g_game.players; cur; cur = cur->next) {
        if (cur->state != PLAYER_UNAUTH) {
            char *map_msg = game_format_global_map(&g_game, cur, remaining_sec);
            if (map_msg) {
                proto_send_locked(cur->sockfd, &cur->send_mutex, map_msg);
                free(map_msg);
            }
        }
    }
}

/* =========================================================================
 * Thread timer / broadcaster periodico (ogni T secondi + timeout globale)
 * ========================================================================= */

static void *broadcaster_thread(void *arg) {
    (void)arg;
    time_t last_broadcast = 0;

    pthread_mutex_lock(&g_game.game_mutex);
    while (!g_shutdown) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;

        pthread_cond_timedwait(&g_stop_cond, &g_game.game_mutex, &ts);
        if (g_shutdown) break;

        if (g_game.status != GAME_RUNNING || !g_game.timer_started) {
            continue;
        }

        time_t now = time(NULL);
        int rem = game_remaining_seconds(&g_game);

        if (rem <= 0) {
            g_game.status = GAME_ENDED_TIMEOUT;
            broadcast_game_over_locked();
            continue;
        }

        if (last_broadcast == 0) {
            last_broadcast = g_game.start_time;
        }

        if (now - last_broadcast >= g_game.broadcast_interval_sec) {
            last_broadcast = now;
            broadcast_global_maps_locked(rem);
        }
    }
    pthread_mutex_unlock(&g_game.game_mutex);
    return NULL;
}

/* =========================================================================
 * Elaborazione comandi del singolo client
 * ========================================================================= */

static void resolve_peer_name(const struct sockaddr_storage *addr, socklen_t len,
                              char *out, size_t out_size) {
    /* Prima tenta il nome simbolico; se non disponibile usa l'indirizzo IP */
    if (getnameinfo((const struct sockaddr *)addr, len,
                    out, (socklen_t)out_size, NULL, 0, NI_NAMEREQD) == 0) {
        return;
    }
    if (getnameinfo((const struct sockaddr *)addr, len,
                    out, (socklen_t)out_size, NULL, 0, NI_NUMERICHOST) == 0) {
        return;
    }
    snprintf(out, out_size, "unknown");
}

static bool process_command(Player *p, const char *line) {
    char cmd[32] = {0};
    char arg1[PROTO_MAX_NICK + 8] = {0};
    char arg2[PROTO_MAX_PASS + 8] = {0};
    char extra[16] = {0};

    int ntok = sscanf(line, "%31s %39s %71s %15s", cmd, arg1, arg2, extra);
    if (ntok <= 0) return true; /* riga vuota: ignora */

    /* Normalizza il comando in maiuscolo */
    for (size_t i = 0; cmd[i]; i++) {
        cmd[i] = (char)toupper((unsigned char)cmd[i]);
    }

    if (strcmp(cmd, "QUIT") == 0) {
        proto_send_locked(p->sockfd, &p->send_mutex, "OK BYE Arrivederci\n");
        return false;
    }

    if (strcmp(cmd, "REGISTER") == 0) {
        if (ntok != 3 ||
            !is_valid_token(arg1, PROTO_MAX_NICK, true) ||
            !is_valid_token(arg2, PROTO_MAX_PASS, false)) {
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR BAD_ARGS Uso: REGISTER <nick> <password>\n");
            return true;
        }
        int rc = auth_register(arg1, arg2);
        if (rc == 0) {
            log_msg("REGISTRAZIONE utente=%s host=%s", arg1, p->host_info);
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "OK REGISTERED Registrazione completata\n");
        } else if (rc == 1) {
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR USER_EXISTS Nickname gia' registrato\n");
        } else {
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR SERVER Errore salvataggio credenziali\n");
        }
        return true;
    }

    if (strcmp(cmd, "LOGIN") == 0) {
        if (ntok != 3) {
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR BAD_ARGS Uso: LOGIN <nick> <password>\n");
            return true;
        }

        if (!auth_verify(arg1, arg2)) {
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR AUTH_FAILED Credenziali non valide\n");
            return true;
        }

        char *local_map = NULL;
        const char *err_msg = NULL;

        pthread_mutex_lock(&g_game.game_mutex);
        if (p->state != PLAYER_UNAUTH) {
            err_msg = "ERR ALREADY_LOGGED Utente gia' autenticato\n";
        } else if (g_game.status != GAME_RUNNING) {
            err_msg = "ERR GAME_OVER La partita e' gia' terminata\n";
        } else if (player_find_by_nick(&g_game, arg1) != NULL) {
            err_msg = "ERR ALREADY_ONLINE Utente gia' connesso\n";
        } else if (game_spawn_player(&g_game, p, arg1) < 0) {
            err_msg = "ERR SERVER Impossibile posizionare il giocatore\n";
        } else {
            local_map = game_format_local_map(&g_game, p);
        }
        pthread_mutex_unlock(&g_game.game_mutex);

        if (err_msg) {
            proto_send_locked(p->sockfd, &p->send_mutex, err_msg);
        } else {
            log_msg("LOGIN utente=%s host=%s pos=(%d,%d)",
                    p->nickname, p->host_info, p->row, p->col);
            char ok_buf[128];
            snprintf(ok_buf, sizeof(ok_buf), "OK LOGIN Benvenuto %s\n", p->nickname);
            proto_send_locked(p->sockfd, &p->send_mutex, ok_buf);
            if (local_map) {
                proto_send_locked(p->sockfd, &p->send_mutex, local_map);
                free(local_map);
            }
        }
        return true;
    }

    /* Tutti i comandi successivi richiedono autenticazione */
    pthread_mutex_lock(&g_game.game_mutex);
    if (p->state == PLAYER_UNAUTH) {
        pthread_mutex_unlock(&g_game.game_mutex);
        proto_send_locked(p->sockfd, &p->send_mutex,
                          "ERR NOT_AUTH Esegui prima LOGIN\n");
        return true;
    }

    if (strcmp(cmd, "MOVE") == 0) {
        if (ntok != 2 || strlen(arg1) != 1) {
            pthread_mutex_unlock(&g_game.game_mutex);
            proto_send_locked(p->sockfd, &p->send_mutex,
                              "ERR BAD_ARGS Uso: MOVE <W|A|S|D>\n");
            return true;
        }

        MoveResult res = game_move_player(&g_game, p, arg1[0]);
        char *local_map = NULL;
        bool trigger_game_over = false;
        int cur_score = p->score;
        int cur_row = p->row;
        int cur_col = p->col;
        char nick_copy[PROTO_MAX_NICK];
        snprintf(nick_copy, sizeof(nick_copy), "%s", p->nickname);

        if (res == MOVE_OK || res == MOVE_PICKUP || res == MOVE_EXITED) {
            local_map = game_format_local_map(&g_game, p);
            if (res == MOVE_EXITED) {
                trigger_game_over = game_check_all_exited(&g_game);
            }
        }

        if (trigger_game_over) {
            /* Invia prima EVENT/LOCAL_MAP al giocatore uscito, poi GAME_OVER a tutti */
            char ev_buf[128];
            snprintf(ev_buf, sizeof(ev_buf),
                     "EVENT EXITED Hai raggiunto l'uscita! Oggetti: %d\n", cur_score);
            proto_send_locked(p->sockfd, &p->send_mutex, ev_buf);
            if (local_map) {
                proto_send_locked(p->sockfd, &p->send_mutex, local_map);
                free(local_map);
                local_map = NULL;
            }
            log_msg("USCITA utente=%s pos=(%d,%d) oggetti=%d",
                    nick_copy, cur_row, cur_col, cur_score);
            broadcast_game_over_locked();
            pthread_mutex_unlock(&g_game.game_mutex);
            return true;
        }

        pthread_mutex_unlock(&g_game.game_mutex);

        switch (res) {
            case MOVE_OK:
                break;
            case MOVE_PICKUP: {
                log_msg("CONQUISTA utente=%s pos=(%d,%d) oggetti=%d",
                        nick_copy, cur_row, cur_col, cur_score);
                char ev_buf[128];
                snprintf(ev_buf, sizeof(ev_buf),
                         "EVENT PICKUP Oggetto raccolto! Totale: %d\n", cur_score);
                proto_send_locked(p->sockfd, &p->send_mutex, ev_buf);
                break;
            }
            case MOVE_EXITED: {
                log_msg("USCITA utente=%s pos=(%d,%d) oggetti=%d",
                        nick_copy, cur_row, cur_col, cur_score);
                char ev_buf[128];
                snprintf(ev_buf, sizeof(ev_buf),
                         "EVENT EXITED Hai raggiunto l'uscita! Oggetti: %d\n", cur_score);
                proto_send_locked(p->sockfd, &p->send_mutex, ev_buf);
                break;
            }
            case MOVE_BLOCKED_WALL:
                proto_send_locked(p->sockfd, &p->send_mutex,
                                  "ERR WALL Movimento bloccato da un muro\n");
                break;
            case MOVE_INVALID_DIR:
                proto_send_locked(p->sockfd, &p->send_mutex,
                                  "ERR BAD_DIR Direzione valida: W, A, S, D\n");
                break;
            case MOVE_INVALID_STATE:
                proto_send_locked(p->sockfd, &p->send_mutex,
                                  "ERR CANNOT_MOVE Partita terminata o giocatore gia' uscito\n");
                break;
        }

        if (local_map) {
            proto_send_locked(p->sockfd, &p->send_mutex, local_map);
            free(local_map);
        }
        return true;
    }

    if (strcmp(cmd, "LOCAL") == 0) {
        char *msg = game_format_local_map(&g_game, p);
        pthread_mutex_unlock(&g_game.game_mutex);
        if (msg) {
            proto_send_locked(p->sockfd, &p->send_mutex, msg);
            free(msg);
        }
        return true;
    }

    if (strcmp(cmd, "GLOBAL") == 0) {
        int rem = game_remaining_seconds(&g_game);
        char *msg = game_format_global_map(&g_game, p, rem);
        pthread_mutex_unlock(&g_game.game_mutex);
        if (msg) {
            proto_send_locked(p->sockfd, &p->send_mutex, msg);
            free(msg);
        }
        return true;
    }

    if (strcmp(cmd, "USERS") == 0) {
        char *msg = game_format_users_list(&g_game);
        pthread_mutex_unlock(&g_game.game_mutex);
        if (msg) {
            proto_send_locked(p->sockfd, &p->send_mutex, msg);
            free(msg);
        }
        return true;
    }

    pthread_mutex_unlock(&g_game.game_mutex);
    proto_send_locked(p->sockfd, &p->send_mutex, "ERR BAD_CMD Comando sconosciuto\n");
    return true;
}

/* =========================================================================
 * Thread worker per ogni client connesso
 * ========================================================================= */

static void *client_worker(void *arg) {
    ClientConnArg *conn = (ClientConnArg *)arg;
    int sockfd = conn->sockfd;
    char host_info[128];

    resolve_peer_name(&conn->addr, conn->addr_len, host_info, sizeof(host_info));
    free(conn);

    /* Timeout di scrittura per impedire che un client bloccato rallenti il broadcast */
    struct timeval tv;
    tv.tv_sec = SEND_TIMEOUT_SEC;
    tv.tv_usec = 0;
    setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    Player *p = player_create(sockfd, host_info);
    pthread_mutex_lock(&g_game.game_mutex);
    if (!p || g_shutdown) {
        g_active_workers--;
        if (g_active_workers == 0) pthread_cond_signal(&g_workers_cond);
        pthread_mutex_unlock(&g_game.game_mutex);
        close(sockfd);
        player_destroy(p);
        return NULL;
    }

    player_add(&g_game, p);
    pthread_mutex_unlock(&g_game.game_mutex);

    log_msg("CONNESSIONE host=%s fd=%d", host_info, sockfd);

    proto_send_locked(p->sockfd, &p->send_mutex,
                      "OK WELCOME Benvenuto nel Labirinto! Usa REGISTER o LOGIN\n");

    char line[PROTO_MAX_LINE];
    while (!is_shutting_down()) {
        ssize_t n = proto_recv_line(sockfd, line, sizeof(line));
        if (n == 0) {
            break; /* Client disconnesso */
        }
        if (n < 0) {
            if (errno == EMSGSIZE) {
                proto_send_locked(p->sockfd, &p->send_mutex,
                                  "ERR LINE_TOO_LONG Riga troppo lunga\n");
                continue;
            }
            break;
        }
        if (!process_command(p, line)) {
            break;
        }
    }

    /* Rimozione pulita del giocatore e verifica condizione "tutti usciti" */
    pthread_mutex_lock(&g_game.game_mutex);
    char nick_copy[PROTO_MAX_NICK];
    snprintf(nick_copy, sizeof(nick_copy), "%s",
             (p->state != PLAYER_UNAUTH) ? p->nickname : "-");

    player_remove(&g_game, p);
    if (game_check_all_exited(&g_game)) {
        broadcast_game_over_locked();
    }
    g_active_workers--;
    if (g_active_workers == 0) pthread_cond_signal(&g_workers_cond);
    pthread_mutex_unlock(&g_game.game_mutex);

    log_msg("DISCONNESSIONE utente=%s host=%s", nick_copy, host_info);
    close(sockfd);
    player_destroy(p);
    return NULL;
}

/* =========================================================================
 * Main: parsing argomenti, socket TCP e accept loop
 * ========================================================================= */

static int parse_positive_int(const char *s, int min_val, int max_val) {
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < min_val || v > max_val) {
        return -1;
    }
    return (int)v;
}

int main(int argc, char *argv[]) {
    if (argc < 2 || argc > 7) {
        fprintf(stderr,
                "Uso: %s <porta> [righe] [colonne] [T_broadcast_sec] [timeout_sec] [file_log]\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    int port = parse_positive_int(argv[1], 1, 65535);
    int rows = (argc >= 3) ? parse_positive_int(argv[2], 5, 100) : DEFAULT_MAZE_ROWS;
    int cols = (argc >= 4) ? parse_positive_int(argv[3], 5, 100) : DEFAULT_MAZE_COLS;
    int bcast_sec = (argc >= 5) ? parse_positive_int(argv[4], 1, 3600) : DEFAULT_BROADCAST_SEC;
    int timeout_sec = (argc >= 6) ? parse_positive_int(argv[5], 10, 86400) : DEFAULT_TIMEOUT_SEC;
    const char *log_path = (argc >= 7) ? argv[6] : DEFAULT_LOG_FILE;

    if (port < 0 || rows < 0 || cols < 0 || bcast_sec < 0 || timeout_sec < 0) {
        fprintf(stderr, "Errore: parametri numerici non validi.\n");
        return EXIT_FAILURE;
    }

    /* Ignora SIGPIPE per evitare terminazione su socket chiuso dal client */
    struct sigaction sa_pipe;
    memset(&sa_pipe, 0, sizeof(sa_pipe));
    sa_pipe.sa_handler = SIG_IGN;
    sigemptyset(&sa_pipe.sa_mask);
    if (sigaction(SIGPIPE, &sa_pipe, NULL) < 0) {
        perror("sigaction(SIGPIPE)");
        return EXIT_FAILURE;
    }

    /* Gestione SIGINT / SIGTERM senza SA_RESTART per sbloccare accept() */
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

    if (log_init(log_path) < 0) {
        perror("log_init");
        return EXIT_FAILURE;
    }

    srand((unsigned int)time(NULL));
    if (game_init(&g_game, rows, cols, bcast_sec, timeout_sec) < 0) {
        fprintf(stderr, "Errore: inizializzazione labirinto fallita.\n");
        log_close();
        return EXIT_FAILURE;
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        game_destroy(&g_game);
        log_close();
        return EXIT_FAILURE;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in srv_addr;
    memset(&srv_addr, 0, sizeof(srv_addr));
    srv_addr.sin_family = AF_INET;
    srv_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    srv_addr.sin_port = htons((uint16_t)port);

    if (bind(listen_fd, (struct sockaddr *)&srv_addr, sizeof(srv_addr)) < 0) {
        perror("bind");
        close(listen_fd);
        game_destroy(&g_game);
        log_close();
        return EXIT_FAILURE;
    }

    if (listen(listen_fd, LISTEN_BACKLOG) < 0) {
        perror("listen");
        close(listen_fd);
        game_destroy(&g_game);
        log_close();
        return EXIT_FAILURE;
    }

    pthread_t bcast_tid;
    if (create_thread_masked(&bcast_tid, broadcaster_thread, NULL) != 0) {
        perror("pthread_create(broadcaster)");
        close(listen_fd);
        game_destroy(&g_game);
        log_close();
        return EXIT_FAILURE;
    }

    log_msg("SERVER_AVVIATO porta=%d mappa=%dx%d oggetti=%d uscite=%d broadcast=%ds timeout=%ds",
            port, rows, cols, g_game.total_objects, g_game.num_exits, bcast_sec, timeout_sec);

    /* Ciclo principale di accettazione connessioni */
    while (!g_stop) {
        ClientConnArg *arg = malloc(sizeof(ClientConnArg));
        if (!arg) continue;
        arg->addr_len = sizeof(arg->addr);

        arg->sockfd = accept(listen_fd, (struct sockaddr *)&arg->addr, &arg->addr_len);
        if (arg->sockfd < 0) {
            free(arg);
            if (errno == EINTR) continue;
            log_msg("ERRORE accept: %s", strerror(errno));
            continue;
        }

        pthread_mutex_lock(&g_game.game_mutex);
        g_active_workers++;
        pthread_mutex_unlock(&g_game.game_mutex);

        pthread_t tid;
        if (create_thread_masked(&tid, client_worker, arg) != 0) {
            log_msg("ERRORE pthread_create worker");
            close(arg->sockfd);
            free(arg);
            pthread_mutex_lock(&g_game.game_mutex);
            g_active_workers--;
            if (g_active_workers == 0) pthread_cond_signal(&g_workers_cond);
            pthread_mutex_unlock(&g_game.game_mutex);
            continue;
        }
        pthread_detach(tid);
    }

    /* Chiusura ordinata del server */
    close(listen_fd);

    pthread_mutex_lock(&g_game.game_mutex);
    g_shutdown = true;
    pthread_cond_broadcast(&g_stop_cond);
    for (Player *cur = g_game.players; cur; cur = cur->next) {
        shutdown(cur->sockfd, SHUT_RDWR);
    }
    pthread_mutex_unlock(&g_game.game_mutex);

    pthread_join(bcast_tid, NULL);

    pthread_mutex_lock(&g_game.game_mutex);
    while (g_active_workers > 0) {
        pthread_cond_wait(&g_workers_cond, &g_game.game_mutex);
    }
    pthread_mutex_unlock(&g_game.game_mutex);

    log_msg("SERVER_ARRESTATO");
    game_destroy(&g_game);
    log_close();
    return EXIT_SUCCESS;
}