#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SERVER_BIN="$(readlink -f "${SERVER_BIN:-$ROOT_DIR/bin/server}")"
CLIENT_BIN="$(readlink -f "${CLIENT_BIN:-$ROOT_DIR/bin/client}")"
PORT="${PORT:-5555}"

WORKDIR="$(mktemp -d)"
SRV_PID=""
ANCHOR_PID=""

cleanup() {
    if [[ -n "$ANCHOR_PID" ]] && kill -0 "$ANCHOR_PID" 2>/dev/null; then
        kill "$ANCHOR_PID" 2>/dev/null || true
        wait "$ANCHOR_PID" 2>/dev/null || true
    fi
    if [[ -n "$SRV_PID" ]] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill -INT "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
    rm -rf "$WORKDIR"
}
trap cleanup EXIT

pass() { echo "[PASS] $1"; }
fail() { echo "[FAIL] $1"; exit 1; }

if [[ ! -x "$SERVER_BIN" || ! -x "$CLIENT_BIN" ]]; then
    fail "Binari non trovati: $SERVER_BIN / $CLIENT_BIN (esegui prima make)"
fi

echo "=== Avvio test su $SERVER_BIN (porta $PORT) ==="

# Avvia server nella cartella temporanea: 11x11, broadcast 2s, timeout 14s
(
    cd "$WORKDIR"
    exec "$SERVER_BIN" "$PORT" 11 11 2 14 "$WORKDIR/server.log" \
        </dev/null >"$WORKDIR/server.stdout" 2>"$WORKDIR/server.stderr"
) &
SRV_PID=$!
sleep 0.5

kill -0 "$SRV_PID" 2>/dev/null || fail "Il server non si e' avviato (stderr: $(cat "$WORKDIR/server.stderr"))"

# 1. Verifica che il server non scriva nulla su stdout
[[ ! -s "$WORKDIR/server.stdout" ]] || fail "Il server ha scritto su stdout!"
pass "Server silenzioso su stdout"

# Giocatore "ancora" fermo in partita: evita ALL_EXITED precoce e riceve broadcast/timeout
(printf "REGISTER anchor pw_anchor\nLOGIN anchor pw_anchor\n"; sleep 16; printf "QUIT\n") \
    | "$CLIENT_BIN" 127.0.0.1 "$PORT" >"$WORKDIR/anchor.out" &
ANCHOR_PID=$!
for _ in $(seq 1 30); do
    grep -q "LOGIN utente=anchor" "$WORKDIR/server.log" 2>/dev/null && break
    sleep 0.1
done
grep -q "LOGIN utente=anchor" "$WORKDIR/server.log" || fail "Login del giocatore anchor fallito"

# 2. Edge case: comandi senza login, registrazione, duplicati, direzione invalida
OUT1=$(printf "LOCAL\nREGISTER alice pass1\nREGISTER alice pass1\nLOGIN alice wrong\nLOGIN alice pass1\nMOVE X\nW\nA\nS\nD\nQUIT\n" \
    | "$CLIENT_BIN" 127.0.0.1 "$PORT")

grep -q "ERRORE NOT_AUTH"          <<<"$OUT1" || fail "Manca ERR NOT_AUTH"
grep -q "Registrazione completata" <<<"$OUT1" || fail "Registrazione alice fallita"
grep -q "ERRORE USER_EXISTS"       <<<"$OUT1" || fail "Manca ERR USER_EXISTS"
grep -q "ERRORE AUTH_FAILED"       <<<"$OUT1" || fail "Manca ERR AUTH_FAILED"
grep -q "Benvenuto alice"          <<<"$OUT1" || fail "Login alice fallito"
grep -q "ERRORE BAD_DIR"           <<<"$OUT1" || fail "Manca ERR BAD_DIR su MOVE X"
pass "Validazione autenticazione, errori e movimenti W/A/S/D"

# 3. Doppio login simultaneo dello stesso utente
(printf "LOGIN alice pass1\n"; sleep 1.5; printf "QUIT\n") \
    | "$CLIENT_BIN" 127.0.0.1 "$PORT" >"$WORKDIR/alice1.out" &
P1=$!
sleep 0.3
OUT_DUP=$(printf "LOGIN alice pass1\nQUIT\n" | "$CLIENT_BIN" 127.0.0.1 "$PORT")
wait "$P1"
grep -q "ERRORE ALREADY_ONLINE" <<<"$OUT_DUP" || fail "Manca ERR ALREADY_ONLINE su doppio login"
pass "Blocco doppio login simultaneo"

# 4. Riga troppo lunga (> 512 byte) tramite connessione TCP diretta
LONG_STR="$(printf 'A%.0s' {1..600})"
exec 3<>/dev/tcp/127.0.0.1/"$PORT"
read -r _ <&3
printf "%s\nQUIT\n" "$LONG_STR" >&3
OUT_LONG="$(cat <&3)"
exec 3<&- 3>&-
grep -q "ERR LINE_TOO_LONG" <<<"$OUT_LONG" || fail "Manca ERR LINE_TOO_LONG"
grep -q "OK BYE"            <<<"$OUT_LONG" || fail "Framing perso dopo riga troppo lunga"
pass "Gestione riga > 512 byte senza desincronizzazione"

# 5. Disconnessione brusca (SIGPIPE resilience)
(printf "REGISTER ghost p1\nLOGIN ghost p1\n"; sleep 5) \
    | "$CLIENT_BIN" 127.0.0.1 "$PORT" >/dev/null &
GHOST_PID=$!
sleep 0.3
kill -9 "$GHOST_PID" 2>/dev/null || true
wait "$GHOST_PID" 2>/dev/null || true
sleep 0.2
kill -0 "$SRV_PID" 2>/dev/null || fail "Server crashato dopo kill -9 di un client"
pass "Resilienza a disconnessione improvvisa (SIGPIPE)"

# 6. Stress concorrente: 20 client simultanei
PIDS=()
for i in $(seq 1 20); do
    (
        printf "REGISTER bot_%d pw%d\nLOGIN bot_%d pw%d\nW\nD\nS\nA\nUSERS\nGLOBAL\nQUIT\n" \
            "$i" "$i" "$i" "$i" \
            | "$CLIENT_BIN" 127.0.0.1 "$PORT" >"$WORKDIR/bot_$i.out"
    ) &
    PIDS+=($!)
done

for pid in "${PIDS[@]}"; do
    wait "$pid" || fail "Uno dei 20 client concorrenti e' fallito"
done

LOGINS_OK=$(grep -c "LOGIN utente=bot_" "$WORKDIR/server.log" || true)
[[ "$LOGINS_OK" -eq 20 ]] || fail "Attesi 20 login nel log, trovati $LOGINS_OK"
pass "Stress concorrente con 20 client simultanei (20/20 registrati nel log)"

# 7. Attesa fine partita su anchor: broadcast periodico + GAME_OVER TIMEOUT
wait "$ANCHOR_PID"
ANCHOR_PID=""

grep -q "MAPPA GLOBALE" "$WORKDIR/anchor.out" || fail "Manca push periodico GLOBAL_MAP"
grep -q "FINE PARTITA (tempo scaduto)" "$WORKDIR/anchor.out" || fail "Manca GAME_OVER TIMEOUT"
pass "Broadcast periodico GLOBAL_MAP e GAME_OVER per timeout"

# 8. Chiusura ordinata con SIGINT e verifica assenza errori/leak
kill -INT "$SRV_PID"
set +e
wait "$SRV_PID"
SRV_RC=$?
set -e
SRV_PID=""

[[ "$SRV_RC" -eq 0 ]] || fail "Server terminato con exit code $SRV_RC (stderr: $(cat "$WORKDIR/server.stderr"))"
[[ ! -s "$WORKDIR/server.stdout" ]] || fail "Il server ha scritto su stdout durante l'esecuzione!"
grep -q "SERVER_ARRESTATO" "$WORKDIR/server.log" || fail "Manca SERVER_ARRESTATO nel log"

if [[ -s "$WORKDIR/server.stderr" ]]; then
    echo "--- STDERR DEL SERVER (es. segnalazioni Sanitizer) ---"
    cat "$WORKDIR/server.stderr"
    fail "Il server ha prodotto output su stderr"
fi

pass "Chiusura pulita SIGINT, zero output su stdout/stderr"
echo "=== TUTTI I TEST DI FASE 5 SUPERATI ==="