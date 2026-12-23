#ifndef LOGGER_H
#define LOGGER_H

/* Apre il file di log in append e inizializza il mutex. Ritorna 0 o -1. */
int  log_init(const char *filepath);

/* Scrive una riga con timestamp [YYYY-MM-DD HH:MM:SS] sul file di log (thread-safe). */
void log_msg(const char *fmt, ...);

/* Chiude il file di log e distrugge il mutex. */
void log_close(void);

#endif /* LOGGER_H */