// Prueba de humo: 3 jugadores, arranque sincronizado y ganador.
// Uso: npx wrangler dev  (en otra terminal)  y luego  node test/smoke.mjs [url]
const BASE = process.argv[2] || 'http://127.0.0.1:8787';
const WS_BASE = BASE.replace(/^http/, 'ws');

function client(code, peer, name, token = '') {
  const ws = new WebSocket(`${WS_BASE}/rooms/${code}/ws?peer=${peer}&name=${encodeURIComponent(name)}&token=${token}`);
  const inbox = [];
  const waiters = [];
  ws.addEventListener('message', ev => {
    const msg = JSON.parse(ev.data);
    inbox.push(msg);
    for (const w of [...waiters]) if (w.pred(msg)) { waiters.splice(waiters.indexOf(w), 1); w.resolve(msg); }
  });
  const opened = new Promise((res, rej) => { ws.addEventListener('open', res); ws.addEventListener('error', rej); });
  return {
    ws, name, opened,
    send: m => ws.send(JSON.stringify(m)),
    wait(pred, ms = 8000) {
      const found = inbox.find(pred);
      if (found) { inbox.splice(inbox.indexOf(found), 1); return Promise.resolve(found); }
      return new Promise((resolve, reject) => {
        const w = { pred, resolve };
        waiters.push(w);
        setTimeout(() => reject(new Error(`${name}: timeout esperando mensaje`)), ms);
      });
    }
  };
}

const assert = (cond, msg) => { if (!cond) throw new Error('FALLO: ' + msg); console.log('ok -', msg); };

const created = await (await fetch(`${BASE}/rooms`, {
  method: 'POST', body: JSON.stringify({ name: 'Sala de prueba', maxPlayers: 3 })
})).json();
assert(/^[A-Z0-9]{6}$/.test(created.code), `sala creada ${created.code}`);

const host = client(created.code, 'p-host', 'Anfitrion', created.hostToken);
await host.opened;
const a = client(created.code, 'p-a', 'Ana');
const b = client(created.code, 'p-b', 'Beto');
await Promise.all([a.opened, b.opened]);

const rejected = await new Promise(resolve => {
  const extra = new WebSocket(`${WS_BASE}/rooms/${created.code}/ws?peer=p-c&name=C`);
  extra.addEventListener('open', () => { extra.close(); resolve(false); });
  extra.addEventListener('error', () => resolve(true));
});
assert(rejected, 'la sala rechaza al 4.o jugador (max 3)');

const list = await (await fetch(`${BASE}/rooms`)).json();
assert(list.rooms.some(r => r.code === created.code && r.players === 3), 'aparece en la lista publica con 3 jugadores');

a.send({ type: 'start' });
const err = await a.wait(m => m.type === 'error');
assert(/anfitrion/i.test(err.message), 'un invitado no puede iniciar');

const snapshot = { level_id: 'S655-OBOM-MUN7-JPAO', level_name: 'Prueba', nm_play: 'eyJTMCI6e30'.repeat(2000) };
host.send({ type: 'start', levelId: snapshot.level_id, levelName: 'Prueba', snapshot });
const preps = await Promise.all([host, a, b].map(c => c.wait(m => m.type === 'prepare')));
assert(preps.every(p => p.levelId === 'S655-OBOM-MUN7-JPAO'), 'todos reciben "prepare" con el mismo nivel (incluido el anfitrion)');
assert(preps.every(p => p.snapshot && p.snapshot.nm_play === snapshot.nm_play), 'el nivel capturado llega completo a todos');

// El anfitrion carga primero: NO debe recibir "go" hasta que todos esten listos.
host.send({ type: 'ready', matchId: preps[0].matchId });
let earlyGo = false;
host.wait(m => m.type === 'go', 600).then(() => { earlyGo = true; }).catch(() => {});
await new Promise(r => setTimeout(r, 700));
assert(!earlyGo, 'el anfitrion espera congelado aunque cargue antes');

a.send({ type: 'ready', matchId: preps[0].matchId });
b.send({ type: 'ready', matchId: preps[0].matchId });
const gos = await Promise.all([host, a, b].map(c => c.wait(m => m.type === 'go')));
assert(gos.every(g => g.startAt === gos[0].startAt), 'todos reciben la misma hora de salida');

b.send({ type: 'finish', matchId: preps[0].matchId });
const early = await Promise.race([host.wait(m => m.type === 'winner', 500).then(() => true, () => false), new Promise(r => setTimeout(() => r(false), 600))]);
assert(!early, 'no se puede ganar antes de la salida');

await new Promise(r => setTimeout(r, Math.max(0, gos[0].startAt - Date.now()) + 100));
a.send({ type: 'finish', matchId: preps[0].matchId });
b.send({ type: 'finish', matchId: preps[0].matchId });
const winners = await Promise.all([host, a, b].map(c => c.wait(m => m.type === 'winner')));
assert(winners.every(w => w.name === 'Ana'), 'gana el primero en llegar (Ana) y todos lo ven');

host.ws.close();
const room = await a.wait(m => m.type === 'room' && m.room.hostPeer !== 'p-host');
assert(room.room.hostPeer === 'p-a' || room.room.hostPeer === 'p-b', 'si el anfitrion se va, otro jugador pasa a ser anfitrion');

a.ws.close(); b.ws.close();
console.log('\nTODO OK');
process.exit(0);
