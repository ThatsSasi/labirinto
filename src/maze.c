#include "maze.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Helper interni: indicizzazione griglia e buffer dinamico di stringhe
 * ========================================================================= */

static inline int cell_idx(const GameState *gs, int r, int c) {
    return r * gs->cols + c;
}

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

static int sb_init(StrBuf *sb, size_t initial_cap) {
    sb->data = malloc(initial_cap);
    if (!sb->data) return -1;
    sb->data[0] = '\0';
    sb->len = 0;
    sb->cap = initial_cap;
    return 0;
}

static int sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return 0;
    size_t new_cap = sb->cap * 2;
    while (new_cap < sb->len + extra + 1) {
        new_cap *= 2;
    }
    char *tmp = realloc(sb->data, new_cap);
    if (!tmp) return -1;
    sb->data = tmp;
    sb->cap = new_cap;
    return 0;
}

static int sb_append_char(StrBuf *sb, char ch) {
    if (sb_reserve(sb, 1) < 0) return -1;
    sb->data[sb->len++] = ch;
    sb->data[sb->len] = '\0';
    return 0;
}

static int sb_appendf(StrBuf *sb, const char *fmt, ...) {
    va_list ap, ap_copy;
    va_start(ap, fmt);
    va_copy(ap_copy, ap);

    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);

    if (needed < 0 || sb_reserve(sb, (size_t)needed) < 0) {
        va_end(ap_copy);
        return -1;
    }

    vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, ap_copy);
    va_end(ap_copy);
    sb->len += (size_t)needed;
    return 0;
}

/* =========================================================================
 * Generazione del labirinto risolvibile (Randomized Iterative DFS)
 * ========================================================================= */

typedef struct {
    int r;
    int c;
} Cell;

static void shuffle_cells(Cell *arr, size_t n) {
    for (size_t i = n; i > 1; i--) {
        size_t j = (size_t)(rand() % (int)i);
        Cell tmp = arr[i - 1];
        arr[i - 1] = arr[j];
        arr[j] = tmp;
    }
}

static int generate_maze(GameState *gs) {
    int R = gs->rows;
    int C = gs->cols;
    size_t total = (size_t)R * (size_t)C;

    memset(gs->grid, TILE_WALL, total);

    Cell *stack = malloc(total * sizeof(Cell));
    if (!stack) return -1;

    /* 1. Scava i corridoi con DFS iterativa partendo da (1, 1) */
    size_t top = 0;
    gs->grid[cell_idx(gs, 1, 1)] = TILE_EMPTY;
    stack[top++] = (Cell){1, 1};

    const int dr[4] = {-2, 2, 0, 0};
    const int dc[4] = {0, 0, -2, 2};

    while (top > 0) {
        Cell cur = stack[top - 1];
        int dirs[4];
        int n_dirs = 0;

        for (int i = 0; i < 4; i++) {
            int nr = cur.r + dr[i];
            int nc = cur.c + dc[i];
            if (nr > 0 && nr < R - 1 && nc > 0 && nc < C - 1 &&
                gs->grid[cell_idx(gs, nr, nc)] == TILE_WALL) {
                dirs[n_dirs++] = i;
            }
        }

        if (n_dirs == 0) {
            top--;
        } else {
            int d = dirs[rand() % n_dirs];
            int mr = cur.r + dr[d] / 2;
            int mc = cur.c + dc[d] / 2;
            int nr = cur.r + dr[d];
            int nc = cur.c + dc[d];

            gs->grid[cell_idx(gs, mr, mc)] = TILE_EMPTY;
            gs->grid[cell_idx(gs, nr, nc)] = TILE_EMPTY;
            stack[top++] = (Cell){nr, nc};
        }
    }

    free(stack);

    /* 2. Apri circa il 12% dei muri interni per creare percorsi multipli */
    for (int r = 1; r < R - 1; r++) {
        for (int c = 1; c < C - 1; c++) {
            if (gs->grid[cell_idx(gs, r, c)] != TILE_WALL) continue;

            bool vertical_bridge =
                gs->grid[cell_idx(gs, r - 1, c)] == TILE_EMPTY &&
                gs->grid[cell_idx(gs, r + 1, c)] == TILE_EMPTY;
            bool horizontal_bridge =
                gs->grid[cell_idx(gs, r, c - 1)] == TILE_EMPTY &&
                gs->grid[cell_idx(gs, r, c + 1)] == TILE_EMPTY;

            if ((vertical_bridge || horizontal_bridge) && (rand() % 100) < 12) {
                gs->grid[cell_idx(gs, r, c)] = TILE_EMPTY;
            }
        }
    }

    /* 3. Raccogli tutte le celle libere per posizionare uscite e oggetti */
    Cell *free_cells = malloc(total * sizeof(Cell));
    if (!free_cells) return -1;

    size_t free_count = 0;
    for (int r = 1; r < R - 1; r++) {
        for (int c = 1; c < C - 1; c++) {
            if (gs->grid[cell_idx(gs, r, c)] == TILE_EMPTY) {
                free_cells[free_count++] = (Cell){r, c};
            }
        }
    }

    if (free_count < 4) {
        free(free_cells);
        return -1;
    }

    shuffle_cells(free_cells, free_count);

    int num_exits = (int)(free_count / 35);
    if (num_exits < 2) num_exits = 2;
    if (num_exits > 4) num_exits = 4;
    if ((size_t)num_exits > free_count - 2) num_exits = 1;

    int num_objects = (int)(free_count / 8);
    if (num_objects < 3) num_objects = 3;
    int max_objects = (int)free_count - num_exits - 2; /* lascia spazio per spawn */
    if (max_objects < 1) max_objects = 1;
    if (num_objects > max_objects) num_objects = max_objects;

    size_t idx = 0;
    for (int i = 0; i < num_exits; i++, idx++) {
        gs->grid[cell_idx(gs, free_cells[idx].r, free_cells[idx].c)] = TILE_EXIT;
    }
    for (int i = 0; i < num_objects; i++, idx++) {
        gs->grid[cell_idx(gs, free_cells[idx].r, free_cells[idx].c)] = TILE_OBJECT;
    }

    gs->num_exits = num_exits;
    gs->total_objects = num_objects;
    gs->remaining_objects = num_objects;

    free(free_cells);
    return 0;
}

/* =========================================================================
 * Ciclo di vita di GameState e lista dinamica giocatori
 * ========================================================================= */

int game_init(GameState *gs, int rows, int cols, int broadcast_sec, int timeout_sec) {
    if (!gs || rows < 5 || cols < 5 || broadcast_sec <= 0 || timeout_sec <= 0) {
        return -1;
    }

    memset(gs, 0, sizeof(*gs));
    gs->rows = rows;
    gs->cols = cols;
    gs->broadcast_interval_sec = broadcast_sec;
    gs->timeout_sec = timeout_sec;
    gs->status = GAME_RUNNING;

    gs->grid = malloc((size_t)rows * (size_t)cols);
    if (!gs->grid) return -1;

    if (pthread_mutex_init(&gs->game_mutex, NULL) != 0) {
        free(gs->grid);
        gs->grid = NULL;
        return -1;
    }

    if (generate_maze(gs) < 0) {
        pthread_mutex_destroy(&gs->game_mutex);
        free(gs->grid);
        gs->grid = NULL;
        return -1;
    }

    return 0;
}

void game_destroy(GameState *gs) {
    if (!gs) return;

    Player *cur = gs->players;
    while (cur) {
        Player *next = cur->next;
        player_destroy(cur);
        cur = next;
    }
    gs->players = NULL;

    free(gs->grid);
    gs->grid = NULL;
    pthread_mutex_destroy(&gs->game_mutex);
}

Player *player_create(int sockfd, const char *host_info) {
    Player *p = calloc(1, sizeof(Player));
    if (!p) return NULL;

    if (pthread_mutex_init(&p->send_mutex, NULL) != 0) {
        free(p);
        return NULL;
    }

    p->sockfd = sockfd;
    p->state = PLAYER_UNAUTH;
    snprintf(p->host_info, sizeof(p->host_info), "%s",
             host_info ? host_info : "unknown");
    return p;
}

void player_add(GameState *gs, Player *p) {
    if (!gs || !p) return;
    p->next = gs->players;
    gs->players = p;
}

void player_remove(GameState *gs, Player *p) {
    if (!gs || !p) return;
    Player **pp = &gs->players;
    while (*pp) {
        if (*pp == p) {
            *pp = p->next;
            p->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

void player_destroy(Player *p) {
    if (!p) return;
    free(p->discovered);
    pthread_mutex_destroy(&p->send_mutex);
    free(p);
}

Player *player_find_by_nick(const GameState *gs, const char *nick) {
    if (!gs || !nick) return NULL;
    for (Player *cur = gs->players; cur; cur = cur->next) {
        if (cur->state != PLAYER_UNAUTH && strcmp(cur->nickname, nick) == 0) {
            return cur;
        }
    }
    return NULL;
}

/* =========================================================================
 * Spawn, fog of war e movimento
 * ========================================================================= */

static void reveal_around(const GameState *gs, Player *p, int radius) {
    for (int dr = -radius; dr <= radius; dr++) {
        for (int dc = -radius; dc <= radius; dc++) {
            int nr = p->row + dr;
            int nc = p->col + dc;
            if (nr >= 0 && nr < gs->rows && nc >= 0 && nc < gs->cols) {
                p->discovered[cell_idx(gs, nr, nc)] = true;
            }
        }
    }
}

int game_spawn_player(GameState *gs, Player *p, const char *nick) {
    if (!gs || !p || !nick) return -1;

    size_t total = (size_t)gs->rows * (size_t)gs->cols;
    Cell *candidates = malloc(total * sizeof(Cell));
    if (!candidates) return -1;

    size_t count = 0;
    for (int r = 1; r < gs->rows - 1; r++) {
        for (int c = 1; c < gs->cols - 1; c++) {
            if (gs->grid[cell_idx(gs, r, c)] == TILE_EMPTY) {
                candidates[count++] = (Cell){r, c};
            }
        }
    }

    if (count == 0) {
        free(candidates);
        return -1;
    }

    bool *disc = calloc(total, sizeof(bool));
    if (!disc) {
        free(candidates);
        return -1;
    }

    Cell spawn = candidates[rand() % (int)count];
    free(candidates);

    free(p->discovered);
    p->discovered = disc;
    p->row = spawn.r;
    p->col = spawn.c;
    p->score = 0;
    p->exit_order = 0;
    p->state = PLAYER_PLAYING;
    snprintf(p->nickname, sizeof(p->nickname), "%s", nick);

    /* All'ingresso il giocatore vede inizialmente solo la propria cella */
    p->discovered[cell_idx(gs, p->row, p->col)] = true;

    /* Il timeout globale parte al login del primo giocatore */
    if (!gs->timer_started) {
        gs->timer_started = true;
        gs->start_time = time(NULL);
    }

    return 0;
}

MoveResult game_move_player(GameState *gs, Player *p, char dir) {
    if (!gs || !p || gs->status != GAME_RUNNING || p->state != PLAYER_PLAYING) {
        return MOVE_INVALID_STATE;
    }

    int dr = 0, dc = 0;
    switch (toupper((unsigned char)dir)) {
        case 'W': dr = -1; break; /* Sopra */
        case 'S': dr =  1; break; /* Sotto */
        case 'D': dc =  1; break; /* Destra */
        case 'A': dc = -1; break; /* Sinistra */
        default:  return MOVE_INVALID_DIR;
    }

    int nr = p->row + dr;
    int nc = p->col + dc;

    if (nr < 0 || nr >= gs->rows || nc < 0 || nc >= gs->cols ||
        gs->grid[cell_idx(gs, nr, nc)] == TILE_WALL) {
        return MOVE_BLOCKED_WALL;
    }

    p->row = nr;
    p->col = nc;

    /* Rivela permanentemente l'intorno 3x3 attorno alla nuova posizione */
    reveal_around(gs, p, REVEAL_RADIUS);

    char *cell = &gs->grid[cell_idx(gs, nr, nc)];
    if (*cell == TILE_OBJECT) {
        *cell = TILE_EMPTY;
        p->score++;
        gs->remaining_objects--;
        return MOVE_PICKUP;
    }

    if (*cell == TILE_EXIT) {
        p->state = PLAYER_EXITED;
        p->exit_order = ++gs->next_exit_order;
        return MOVE_EXITED;
    }

    return MOVE_OK;
}

/* =========================================================================
 * Tempo residuo e condizione di fine partita
 * ========================================================================= */

int game_remaining_seconds(const GameState *gs) {
    if (!gs) return 0;
    if (!gs->timer_started) return gs->timeout_sec;

    long elapsed = (long)(time(NULL) - gs->start_time);
    long rem = (long)gs->timeout_sec - elapsed;
    return (rem > 0) ? (int)rem : 0;
}

bool game_check_all_exited(GameState *gs) {
    if (!gs || gs->status != GAME_RUNNING) return false;

    int playing = 0;
    int exited = 0;
    for (const Player *cur = gs->players; cur; cur = cur->next) {
        if (cur->state == PLAYER_PLAYING) playing++;
        else if (cur->state == PLAYER_EXITED) exited++;
    }

    if (exited > 0 && playing == 0) {
        gs->status = GAME_ENDED_ALL_EXITED;
        return true;
    }
    return false;
}

/* =========================================================================
 * Formattazione messaggi di protocollo
 * ========================================================================= */

static bool has_other_player_at(const GameState *gs, const Player *self, int r, int c) {
    for (const Player *cur = gs->players; cur; cur = cur->next) {
        if (cur != self && cur->state == PLAYER_PLAYING &&
            cur->row == r && cur->col == c) {
            return true;
        }
    }
    return false;
}

static char visible_tile_for(const GameState *gs, const Player *p, int r, int c) {
    if (r < 0 || r >= gs->rows || c < 0 || c >= gs->cols) {
        return TILE_UNKNOWN;
    }
    if (r == p->row && c == p->col) {
        return TILE_SELF;
    }
    if (!p->discovered || !p->discovered[cell_idx(gs, r, c)]) {
        return TILE_UNKNOWN;
    }
    if (has_other_player_at(gs, p, r, c)) {
        return TILE_OTHER_PLAYER;
    }
    return gs->grid[cell_idx(gs, r, c)];
}

char *game_format_local_map(const GameState *gs, const Player *p) {
    if (!gs || !p || p->state == PLAYER_UNAUTH) return NULL;

    int win = 2 * LOCAL_VIEW_RADIUS + 1;
    StrBuf sb;
    if (sb_init(&sb, 128) < 0) return NULL;

    if (sb_appendf(&sb, "LOCAL_MAP %d %d %d %d %d\n",
                   win, win, p->row, p->col, p->score) < 0) {
        free(sb.data);
        return NULL;
    }

    for (int dr = -LOCAL_VIEW_RADIUS; dr <= LOCAL_VIEW_RADIUS; dr++) {
        for (int dc = -LOCAL_VIEW_RADIUS; dc <= LOCAL_VIEW_RADIUS; dc++) {
            char ch = visible_tile_for(gs, p, p->row + dr, p->col + dc);
            if (sb_append_char(&sb, ch) < 0) {
                free(sb.data);
                return NULL;
            }
        }
        if (sb_append_char(&sb, '\n') < 0) {
            free(sb.data);
            return NULL;
        }
    }

    if (sb_appendf(&sb, "%s", PROTO_END_MARKER) < 0) {
        free(sb.data);
        return NULL;
    }

    return sb.data;
}

char *game_format_global_map(const GameState *gs, const Player *p, int remaining_sec) {
    if (!gs || !p || p->state == PLAYER_UNAUTH) return NULL;

    size_t est = (size_t)gs->rows * ((size_t)gs->cols + 1) + 64;
    StrBuf sb;
    if (sb_init(&sb, est) < 0) return NULL;

    if (sb_appendf(&sb, "GLOBAL_MAP %d %d %d\n",
                   gs->rows, gs->cols, remaining_sec) < 0) {
        free(sb.data);
        return NULL;
    }

    for (int r = 0; r < gs->rows; r++) {
        for (int c = 0; c < gs->cols; c++) {
            char ch = visible_tile_for(gs, p, r, c);
            if (sb_append_char(&sb, ch) < 0) {
                free(sb.data);
                return NULL;
            }
        }
        if (sb_append_char(&sb, '\n') < 0) {
            free(sb.data);
            return NULL;
        }
    }

    if (sb_appendf(&sb, "%s", PROTO_END_MARKER) < 0) {
        free(sb.data);
        return NULL;
    }

    return sb.data;
}

char *game_format_users_list(const GameState *gs) {
    if (!gs) return NULL;

    int count = 0;
    for (const Player *cur = gs->players; cur; cur = cur->next) {
        if (cur->state != PLAYER_UNAUTH) count++;
    }

    StrBuf sb;
    if (sb_init(&sb, 128) < 0) return NULL;

    if (sb_appendf(&sb, "USERS_LIST %d\n", count) < 0) {
        free(sb.data);
        return NULL;
    }

    for (const Player *cur = gs->players; cur; cur = cur->next) {
        if (cur->state == PLAYER_UNAUTH) continue;
        const char *st = (cur->state == PLAYER_EXITED) ? "EXITED" : "PLAYING";
        if (sb_appendf(&sb, "%s %d %s\n", cur->nickname, cur->score, st) < 0) {
            free(sb.data);
            return NULL;
        }
    }

    if (sb_appendf(&sb, "%s", PROTO_END_MARKER) < 0) {
        free(sb.data);
        return NULL;
    }

    return sb.data;
}

static int compare_players_rank(const void *a, const void *b) {
    const Player *pa = *(const Player *const *)a;
    const Player *pb = *(const Player *const *)b;

    int a_exited = (pa->state == PLAYER_EXITED);
    int b_exited = (pb->state == PLAYER_EXITED);

    /* 1. Chi e' uscito precede chi e' ancora dentro */
    if (a_exited != b_exited) return b_exited - a_exited;

    /* 2. A parita' di stato, vince chi ha piu' oggetti */
    if (pa->score != pb->score) return pb->score - pa->score;

    /* 3. Se entrambi usciti con stessi oggetti, vince chi e' uscito prima */
    if (a_exited && pa->exit_order != pb->exit_order) {
        return pa->exit_order - pb->exit_order;
    }

    /* 4. Ordine deterministico per nickname */
    return strcmp(pa->nickname, pb->nickname);
}

char *game_format_game_over(const GameState *gs) {
    if (!gs) return NULL;

    size_t count = 0;
    size_t exited_count = 0;
    for (const Player *cur = gs->players; cur; cur = cur->next) {
        if (cur->state != PLAYER_UNAUTH) {
            count++;
            if (cur->state == PLAYER_EXITED) exited_count++;
        }
    }

    const Player **arr = NULL;
    if (count > 0) {
        arr = malloc(count * sizeof(const Player *));
        if (!arr) return NULL;

        size_t i = 0;
        for (const Player *cur = gs->players; cur; cur = cur->next) {
            if (cur->state != PLAYER_UNAUTH) arr[i++] = cur;
        }
        qsort(arr, count, sizeof(const Player *), compare_players_rank);
    }

    const char *reason = (gs->status == GAME_ENDED_ALL_EXITED)
                             ? "ALL_EXITED"
                             : "TIMEOUT";
    const char *winner = "NONE";
    int winner_score = 0;

    if (count > 0) {
        winner_score = arr[0]->score;
        if (exited_count == 0 && count >= 2 && arr[0]->score == arr[1]->score) {
            winner = "DRAW";
        } else {
            winner = arr[0]->nickname;
        }
    }

    StrBuf sb;
    if (sb_init(&sb, 256) < 0) {
        free(arr);
        return NULL;
    }

    if (sb_appendf(&sb, "GAME_OVER %s %s %d\n", reason, winner, winner_score) < 0) {
        free(arr);
        free(sb.data);
        return NULL;
    }

    for (size_t i = 0; i < count; i++) {
        const char *st = (arr[i]->state == PLAYER_EXITED) ? "EXITED" : "PLAYING";
        if (sb_appendf(&sb, "%s %d %s\n", arr[i]->nickname, arr[i]->score, st) < 0) {
            free(arr);
            free(sb.data);
            return NULL;
        }
    }

    free(arr);

    if (sb_appendf(&sb, "%s", PROTO_END_MARKER) < 0) {
        free(sb.data);
        return NULL;
    }

    return sb.data;
}