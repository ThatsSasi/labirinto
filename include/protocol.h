#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <sys/types.h>
#include <pthread.h>

#define PROTO_MAX_LINE      512
#define PROTO_MAX_NICK      32
#define PROTO_MAX_PASS      64
#define PROTO_END_MARKER    "END\n"

/* Simboli della mappa condivisi tra server e client */
#define TILE_WALL           '#'
#define TILE_EMPTY          '.'
#define TILE_OBJECT         'O'
#define TILE_EXIT           'E'
#define TILE_SELF           '@'
#define TILE_OTHER_PLAYER   'P'
#define TILE_UNKNOWN        '?'

/*
 * Invia esattamente len byte gestendo scritture parziali ed EINTR.
 * Ritorna 0 in caso di successo, -1 in caso di errore (es. EPIPE, ECONNRESET).
 */
int proto_send_all(int fd, const void *buf, size_t len);

/*
 * Invia una stringa terminata da '\0' acquisendo il mutex di invio del client,
 * evitando che messaggi di worker e broadcaster si mescolino sul socket.
 */
int proto_send_locked(int fd, pthread_mutex_t *send_mutex, const char *msg);

/*
 * Legge una riga terminata da '\n' (max maxlen-1 caratteri, sempre NUL-terminata).
 * Rimuove eventuale '\r\n' o '\n' finale.
 * Ritorna: >0 lunghezza riga, 0 se EOF (client disconnesso), -1 se errore o riga troppo lunga.
 */
ssize_t proto_recv_line(int fd, char *buf, size_t maxlen);

#endif /* PROTOCOL_H */