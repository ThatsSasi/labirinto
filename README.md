# Labirinto Multi-Utente (Progetto di Laboratorio di Sistemi Operativi)

Applicazione client-server in C11/POSIX per l'esplorazione concorrente di un labirinto 2D generato dinamicamente.
Ogni giocatore parte da una cella casuale con visibilità limitata (*fog of war* persistente), raccoglie oggetti (`O`) e cerca di raggiungere un'uscita (`E`) prima dello scadere del tempo.

## Requisiti

* Sistema Linux o WSL2
* Compilatore `gcc` (standard C11, supporto POSIX threads)
* `make` e `bash` (per i test di integrazione)

Nessuna libreria esterna richiesta.

## Struttura del progetto

* `Makefile` – compilazione, unit test e build con sanitizer
* `include/` – header (`maze.h`, `protocol.h`, `logger.h`)
* `src/` – sorgenti (`server.c`, `client.c`, `maze.c`, `protocol.c`, `logger.c`)
* `tests/` – unit test del motore (`test_maze.c`) e test di integrazione (`test_integration.sh`)

## Compilazione e test

```bash
# Compila server e client in bin/
make

# Esegue gli unit test del labirinto
make test

# Esegue la suite di integrazione e stress (20 client concorrenti, segnali, edge case)
./tests/test_integration.sh

# Build e verifica con AddressSanitizer + UBSan
make asan
SERVER_BIN=./bin/server_asan CLIENT_BIN=./bin/client_asan ./tests/test_integration.sh

# Build e verifica con ThreadSanitizer
make tsan
SERVER_BIN=./bin/server_tsan CLIENT_BIN=./bin/client_tsan ./tests/test_integration.sh

# Pulizia eseguibili compilati
make clean
```

> **Nota su WSL2 e ThreadSanitizer:** se compare `FATAL: ThreadSanitizer: unexpected memory mapping`, avvia il test disabilitando ASLR solo per quel comando:
> `setarch $(uname -m) -R env SERVER_BIN=./bin/server_tsan CLIENT_BIN=./bin/client_tsan ./tests/test_integration.sh`

## Avvio

### Server

```bash
./bin/server <porta> [righe] [colonne] [T_broadcast_sec] [timeout_sec] [file_log]
```

Intervalli ammessi per i parametri (i valori di default di griglia, broadcast e timeout sono definiti in `include/maze.h`):

| Parametro | Intervallo / Default |
| :--- | :--- |
| `porta` | `1–65535` (obbligatorio) |
| `righe` | `5–100` (default: `DEFAULT_MAZE_ROWS`) |
| `colonne` | `5–100` (default: `DEFAULT_MAZE_COLS`) |
| `T_broadcast_sec` | `1–3600` (default: `DEFAULT_BROADCAST_SEC`) |
| `timeout_sec` | `10–86400` (default: `DEFAULT_TIMEOUT_SEC`) |
| `file_log` | percorso file (default: `server.log`) |

Esempio:

```bash
./bin/server 5000 11 11 5 300 server.log
```

Il server non scrive su `stdout` e non legge da `stdin`: registra gli eventi su file di log (usando `stderr` solo per errori fatali) e salva le credenziali registrate in `users.db`. Il timer globale parte al primo `LOGIN`. Per arrestare il server in modo ordinato premere `Ctrl+C` (`SIGINT`) o inviare `SIGTERM`.

### Monitoraggio dei log del server

Poiché il server non produce output su `stdout`, è possibile controllare gli eventi da un secondo terminale nella directory del progetto:

```bash
# Monitoraggio in tempo reale (Ctrl+C chiude solo tail, non il server)
tail -f server.log

# Visualizzazione dell'intero file di log
cat server.log

# Scorrimento paginato del log (premere q per uscire)
less server.log
```

*(Sostituire `server.log` con il percorso personalizzato se è stato passato come 6° argomento all'avvio del server.)*

### Client

```bash
./bin/client <host_o_ip> <porta>
```

Esempio:

```bash
./bin/client 127.0.0.1 5000
```

## Comandi disponibili nel client

| Comando | Descrizione |
| :--- | :--- |
| `REGISTER <nick> <password>` | Registra un nuovo account (`nick`: lettere, numeri, `_`, `-`; `password`: caratteri grafici senza spazi) |
| `LOGIN <nick> <password>` | Autentica l'utente ed entra in partita |
| `W` / `A` / `S` / `D` (o `MOVE <W\|A\|S\|D>`) | Muove il giocatore (Su, Sinistra, Giù, Destra) |
| `LOCAL` | Richiede la vista locale aggiornata |
| `GLOBAL` | Richiede la mappa globale scoperta finora |
| `USERS` | Mostra l'elenco dei giocatori |
| `QUIT` | Chiude la sessione in modo ordinato |

## Architettura in breve

* **Server (`src/server.c`):** multithread con `pthreads` (`client_worker` *detached* per ogni client + `broadcaster_thread` dedicato al push periodico e al timeout globale). `SIGPIPE` ignorato; `SIGINT`/`SIGTERM` mascherati nei thread secondari e gestiti dal `main` per uno shutdown ordinato.
* **Client (`src/client.c`):** single-thread con `select()` su `stdin` e socket TCP per gestire input utente e messaggi asincroni del server senza blocchi.
* **Protocollo (`src/protocol.c`):** testuale su TCP, righe terminate da `\n` e blocchi multi-riga conclusi dalla riga `END`.
* **Motore e logging (`src/maze.c`, `src/logger.c`):** logica del labirinto separata dalla rete e logger thread-safe su file.