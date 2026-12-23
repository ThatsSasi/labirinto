#ifndef MAZE_H
#define MAZE_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include <pthread.h>

#include "protocol.h"

#define DEFAULT_MAZE_ROWS       15
#define DEFAULT_MAZE_COLS       15
#define DEFAULT_BROADCAST_SEC   15
#define DEFAULT_TIMEOUT_SEC     300
#define LOCAL_VIEW_RADIUS       2   /* Finestra 5x5: da -2 a +2 */
#define REVEAL_RADIUS           1   /* Scoperta 3x3 ad ogni mossa */

typedef enum {
    PLAYER_UNAUTH = 0,
    PLAYER_PLAYING,
    PLAYER_EXITED
} PlayerState;

typedef enum {
    MOVE_OK = 0,
    MOVE_PICKUP,
    MOVE_EXITED,
    MOVE_BLOCKED_WALL,
    MOVE_INVALID_STATE,
    MOVE_INVALID_DIR
} MoveResult;

typedef enum {
    GAME_RUNNING = 0,
    GAME_ENDED_TIMEOUT,
    GAME_ENDED_ALL_EXITED
} GameStatus;

/* Nodo della lista dinamica dei client/giocatori (nessun limite massimo) */
typedef struct Player {
    int sockfd;
    pthread_mutex_t send_mutex;         /* Lock foglia per invii atomici */

    char host_info[128];                /* Hostname simbolico o IP (per log) */
    char nickname[PROTO_MAX_NICK];
    PlayerState state;

    int row;
    int col;
    int score;
    int exit_order;                     /* Ordine di uscita per tie-break */

    bool *discovered;                   /* Matrice rows*cols di celle scoperte */
    struct Player *next;
} Player;

/* Stato globale del gioco (protetto da game_mutex) */
typedef struct {
    int rows;
    int cols;
    char *grid;                         /* Matrice rows*cols (muri, libero, O, E) */

    int total_objects;
    int remaining_objects;
    int num_exits;

    int broadcast_interval_sec;
    int timeout_sec;
    bool timer_started;
    time_t start_time;

    GameStatus status;
    int next_exit_order;

    Player *players;                    /* Lista concatenata dinamica */
    pthread_mutex_t game_mutex;
} GameState;

/* Ciclo di vita della mappa e dello stato globale */
int  game_init(GameState *gs, int rows, int cols, int broadcast_sec, int timeout_sec);
void game_destroy(GameState *gs);

/* Gestione giocatori (da chiamare con game_mutex acquisito) */
Player *player_create(int sockfd, const char *host_info);
void    player_add(GameState *gs, Player *p);
void    player_remove(GameState *gs, Player *p);
void    player_destroy(Player *p);
Player *player_find_by_nick(const GameState *gs, const char *nick);

/* Ingresso in partita e movimento (da chiamare con game_mutex acquisito) */
int        game_spawn_player(GameState *gs, Player *p, const char *nick);
MoveResult game_move_player(GameState *gs, Player *p, char dir);

/* Formattazione messaggi di protocollo (allocano stringa da liberare con free()) */
char *game_format_local_map(const GameState *gs, const Player *p);
char *game_format_global_map(const GameState *gs, const Player *p, int remaining_sec);
char *game_format_users_list(const GameState *gs);
char *game_format_game_over(const GameState *gs);

/* Controllo fine partita e tempo residuo (da chiamare con game_mutex acquisito) */
int  game_remaining_seconds(const GameState *gs);
bool game_check_all_exited(GameState *gs);

#endif /* MAZE_H */