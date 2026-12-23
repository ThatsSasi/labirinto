#include "protocol.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

int proto_send_all(int fd, const void *buf, size_t len) {
    const char *ptr = (const char *)buf;
    size_t remaining = len;

    while (remaining > 0) {
        ssize_t n = write(fd, ptr, remaining);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        ptr += (size_t)n;
        remaining -= (size_t)n;
    }
    return 0;
}

int proto_send_locked(int fd, pthread_mutex_t *send_mutex, const char *msg) {
    if (fd < 0 || !msg) return -1;

    size_t len = strlen(msg);
    if (send_mutex) pthread_mutex_lock(send_mutex);
    int rc = proto_send_all(fd, msg, len);
    if (send_mutex) pthread_mutex_unlock(send_mutex);
    return rc;
}

ssize_t proto_recv_line(int fd, char *buf, size_t maxlen) {
    if (fd < 0 || !buf || maxlen < 2) return -1;

    size_t i = 0;
    while (1) {
        char ch;
        ssize_t n = read(fd, &ch, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            if (i == 0) return 0; /* EOF pulito */
            buf[i] = '\0';
            return (ssize_t)(i + 1);
        }
        if (ch == '\n') {
            if (i > 0 && buf[i - 1] == '\r') i--;
            buf[i] = '\0';
            return (ssize_t)(i + 1);
        }
        if (i == maxlen - 1) {
            if (ch == '\r') {
                char next;
                ssize_t dn;
                do {
                    dn = read(fd, &next, 1);
                } while (dn < 0 && errno == EINTR);

                if (dn < 0) return -1;
                if (dn > 0 && next == '\n') {
                    buf[i] = '\0';
                    return (ssize_t)(i + 1);
                }
                if (dn == 0) {
                    buf[0] = '\0';
                    errno = EMSGSIZE;
                    return -1;
                }
                /* next != '\n': era un vero overflow, prosegue nello svuotamento */
            }

            /* Riga oltre il limite: svuota fino al prossimo '\n' per mantenere il framing */
            char drain;
            while (1) {
                ssize_t rn = read(fd, &drain, 1);
                if (rn < 0 && errno == EINTR) continue;
                if (rn <= 0 || drain == '\n') break;
            }
            buf[0] = '\0';
            errno = EMSGSIZE;
            return -1;
        }
        buf[i++] = ch;
    }
}