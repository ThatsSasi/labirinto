#include "maze.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Stampa la mappa reale lato server (solo per debug nel test) */
static void print_server_grid(const GameState *gs) {
    printf("=== GRIGLIA REALE SERVER (%dx%d | oggetti=%d | uscite=%d) ===\n",
           gs->rows, gs->cols, gs->total_objects, gs->num_exits);
    for (int r = 0; r < gs->rows; r++) {
        for (int c = 0; c < gs->cols; c++) {
            putchar(gs->grid[r * gs->cols + c]);
        }
        putchar('\n');
    }
    putchar('\n');
}

/* Trova con BFS una sequenza di direzioni ('N','S','E','W') fino a un target */
static int find_path_to(const GameState *gs, int sr, int sc, char target,
                        char *out_dirs, int max_len) {
    int total = gs->rows * gs->cols;
    int *q = malloc((size_t)total * sizeof(int));
    int *parent = malloc((size_t)total * sizeof(int));
    char *pdir = malloc((size_t)total);
    bool *vis = calloc((size_t)total, sizeof(bool));

    int head = 0, tail = 0;
    int start = sr * gs->cols + sc;
    q[tail++] = start;
    vis[start] = true;
    parent[start] = -1;

    const int dr[4] = {-1, 1, 0, 0};
    const int dc[4] = {0, 0, 1, -1};
    const char dc_name[4] = {'W', 'S', 'D', 'A'};

    int found = -1;
    while (head < tail) {
        int cur = q[head++];
        int r = cur / gs->cols;
        int c = cur % gs->cols;
        if (gs->grid[cur] == target) {
            found = cur;
            break;
        }
        for (int i = 0; i < 4; i++) {
            int nr = r + dr[i];
            int nc = c + dc[i];
            if (nr < 0 || nr >= gs->rows || nc < 0 || nc >= gs->cols) continue;
            int nxt = nr * gs->cols + nc;
            if (!vis[nxt] && gs->grid[nxt] != TILE_WALL) {
                vis[nxt] = true;
                parent[nxt] = cur;
                pdir[nxt] = dc_name[i];
                q[tail++] = nxt;
            }
        }
    }

    int len = -1;
    if (found != -1) {
        int steps = 0;
        for (int cur = found; parent[cur] != -1; cur = parent[cur]) steps++;
        if (steps < max_len) {
            len = steps;
            int idx = steps - 1;
            for (int cur = found; parent[cur] != -1; cur = parent[cur]) {
                out_dirs[idx--] = pdir[cur];
            }
            out_dirs[steps] = '\0';
        }
    }

    free(q);
    free(parent);
    free(pdir);
    free(vis);
    return len;
}

int main(void) {
    srand((unsigned int)time(NULL));

    GameState gs;
    assert(game_init(&gs, 11, 11, 15, 300) == 0);
    print_server_grid(&gs);

    Player *mario = player_create(-1, "127.0.0.1");
    Player *luigi = player_create(-1, "127.0.0.1");
    assert(mario && luigi);

    player_add(&gs, mario);
    player_add(&gs, luigi);

    assert(game_spawn_player(&gs, mario, "mario") == 0);
    assert(game_spawn_player(&gs, luigi, "luigi") == 0);
    assert(gs.timer_started == true);

    char *msg = game_format_local_map(&gs, mario);
    printf("=== VISTA LOCALE INIZIALE MARIO (solo propria cella) ===\n%s\n", msg);
    free(msg);

    /* Verifica che dall'ingresso di mario esista un percorso valido verso un'uscita */
    char path[256];
    int steps = find_path_to(&gs, mario->row, mario->col, TILE_EXIT, path, sizeof(path));
    assert(steps > 0);
    printf("Percorso BFS trovato verso uscita (%d passi): %s\n\n", steps, path);

    /* Muovi mario lungo il percorso */
    for (int i = 0; i < steps; i++) {
        MoveResult res = game_move_player(&gs, mario, path[i]);
        assert(res != MOVE_BLOCKED_WALL && res != MOVE_INVALID_STATE && res != MOVE_INVALID_DIR);
        if (res == MOVE_PICKUP) {
            printf("-> Mario ha raccolto un oggetto! Score attuale: %d\n", mario->score);
        } else if (res == MOVE_EXITED) {
            printf("-> Mario ha raggiunto l'uscita! Score finale: %d\n", mario->score);
        }
    }
    assert(mario->state == PLAYER_EXITED);
    assert(game_check_all_exited(&gs) == false); /* luigi e' ancora dentro */

    msg = game_format_global_map(&gs, mario, game_remaining_seconds(&gs));
    printf("\n=== MAPPA GLOBALE MASCHERATA DI MARIO ===\n%s\n", msg);
    free(msg);

    msg = game_format_users_list(&gs);
    printf("=== LISTA UTENTI ===\n%s\n", msg);
    free(msg);

    /* Simuliamo timeout globale: solo mario e' uscito -> vince mario */
    gs.status = GAME_ENDED_TIMEOUT;
    msg = game_format_game_over(&gs);
    printf("=== CLASSIFICA FINALE ===\n%s\n", msg);
    free(msg);

    game_destroy(&gs);
    printf("Tutti i test di Fase 2 superati con successo!\n");
    return 0;
}