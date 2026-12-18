// Servidor de salas para SMM:WE Multiplayer (Cloudflare Workers + Durable Objects).
//
// Rutas:
//   GET  /health                   -> "ok"
//   GET  /rooms                    -> lista de salas publicas
//   POST /rooms  {maxPlayers, name, public}
//                                  -> {code, hostToken}
//   GET  /rooms/<CODE>/ws?name=..&peer=..&token=..   (WebSocket)
//
// Mensajes del cliente (JSON por WebSocket):
//   {type:"ping", t}                       -> {type:"pong", t, server}
//   {type:"setLevel", levelId}             (solo anfitrion)
//   {type:"start", levelId, levelName, snapshot}
//                                          (solo anfitrion) -> todos reciben "prepare".
//                                          snapshot = nivel capturado por el plugin del anfitrion
//   {type:"ready", matchId}                el nivel esta cargado y congelado
//   {type:"finish", matchId}               el jugador toco la meta
//   {type:"setMaxPlayers", maxPlayers}     (solo anfitrion)
//   {type:"kick", peer}                    (solo anfitrion)
//   {type:"setName", name}                 nombre visible (usuario de la cuenta del juego)
//   {type:"setCollision", collision}       (solo anfitrion, solo en la sala) opciones de colision:
//                                          {enabled, startGrace, pipesDoors} (booleanos)
//
// Mensajes del servidor:
//   {type:"room", room}                    estado completo de la sala (tras cada cambio)
//   {type:"prepare", matchId, levelId, levelName, snapshot, hostPeer, collision}
//                                          carga el nivel y espera congelado; collision son las
//                                          opciones fijadas para esta partida
//   {type:"go", matchId, startAt}          descongela en startAt (hora del servidor, ms)
//   {type:"winner", matchId, name, peer}   alguien gano: termina el nivel y muestra el nombre
//   {type:"error", code, message}
//   {type:"finishRejected", reason}        la meta no cuenta (notPlaying, otherMatch, ...)
//
// Arranque sincronizado: nadie (tampoco el anfitrion) empieza al cargar el nivel.
// Todos cargan, se quedan congelados y avisan "ready". Cuando estan todos listos
// (o pasa READY_TIMEOUT_MS) el servidor fija startAt = ahora + COUNTDOWN_MS y todos
// descongelan a la vez segun la hora del servidor (sincronizada con ping/pong).

const READY_TIMEOUT_MS = 25_000;
const COUNTDOWN_MS = 3_500;
const RESULTS_MS = 6_000;
const MAX_PLAYERS_LIMIT = 16;
const NAME_MAX = 24;
const LEVEL_ID_RE = /^[A-Za-z0-9-]{3,32}$/;
const SNAPSHOT_MAX = 900_000; // los mensajes WebSocket de Cloudflare admiten hasta 1 MiB
const CODE_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

function json(data, status = 200) {
  return new Response(JSON.stringify(data), {
    status,
    headers: { 'content-type': 'application/json; charset=utf-8', 'access-control-allow-origin': '*' }
  });
}

function cleanName(value) {
  const name = String(value ?? '').replace(/[\u0000-\u001f]/g, '').trim().slice(0, NAME_MAX);
  return name || 'Jugador';
}

// Opciones de colision de la sala. Lo que falte o no sea booleano toma el valor por defecto.
const COLLISION_DEFAULTS = { enabled: true, startGrace: true, pipesDoors: true };
function cleanCollision(value) {
  const out = { ...COLLISION_DEFAULTS };
  if (value && typeof value === 'object') {
    for (const key of Object.keys(COLLISION_DEFAULTS)) {
      if (typeof value[key] === 'boolean') out[key] = value[key];
    }
  }
  return out;
}

function randomCode(length = 6) {
  const bytes = crypto.getRandomValues(new Uint8Array(length));
  return Array.from(bytes, b => CODE_ALPHABET[b % CODE_ALPHABET.length]).join('');
}

function randomToken() {
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  return Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const parts = url.pathname.split('/').filter(Boolean);

    if (request.method === 'OPTIONS') {
      return new Response(null, {
        headers: {
          'access-control-allow-origin': '*',
          'access-control-allow-methods': 'GET, POST',
          'access-control-allow-headers': 'content-type'
        }
      });
    }

    if (parts.length === 1 && parts[0] === 'health') return new Response('ok');

    const directory = env.DIRECTORY.get(env.DIRECTORY.idFromName('global'));

    if (parts.length === 1 && parts[0] === 'rooms') {
      if (request.method === 'GET') return directory.fetch('https://do/list');
      if (request.method === 'POST') {
        let body = {};
        try { body = await request.json(); } catch { /* cuerpo vacio */ }
        const code = randomCode();
        const hostToken = randomToken();
        const room = env.ROOM.get(env.ROOM.idFromName(code));
        const init = await room.fetch('https://do/init', {
          method: 'POST',
          body: JSON.stringify({
            code,
            hostToken,
            name: cleanName(body.name || 'Sala'),
            maxPlayers: body.maxPlayers,
            isPublic: body.public !== false,
            collision: cleanCollision(body.collision)
          })
        });
        if (!init.ok) return json({ error: 'No se pudo crear la sala' }, 500);
        return json({ code, hostToken });
      }
    }

    if (parts.length === 3 && parts[0] === 'rooms' && parts[2] === 'ws') {
      const code = parts[1].toUpperCase();
      if (!/^[A-Z0-9]{6}$/.test(code)) return json({ error: 'Codigo de sala invalido' }, 400);
      if (request.headers.get('Upgrade') !== 'websocket') return json({ error: 'Se esperaba WebSocket' }, 426);
      const room = env.ROOM.get(env.ROOM.idFromName(code));
      return room.fetch(request);
    }

    return json({ error: 'No encontrado' }, 404);
  }
};

// ---------------------------------------------------------------- directorio

export class Directory {
  constructor(ctx) {
    this.ctx = ctx;
  }

  async fetch(request) {
    const url = new URL(request.url);
    if (url.pathname === '/list') {
      const rooms = (await this.ctx.storage.get('rooms')) || {};
      const now = Date.now();
      // Salas sin actualizar en 2 minutos se consideran muertas.
      const list = Object.values(rooms).filter(r => now - r.updatedAt < 120_000);
      return json({ rooms: list.map(({ updatedAt, ...r }) => r) });
    }
    if (url.pathname === '/update' && request.method === 'POST') {
      const info = await request.json();
      const rooms = (await this.ctx.storage.get('rooms')) || {};
      if (info.remove) delete rooms[info.code];
      else rooms[info.code] = { ...info, updatedAt: Date.now() };
      // Limpieza de salas viejas.
      for (const [code, r] of Object.entries(rooms)) {
        if (Date.now() - r.updatedAt > 600_000) delete rooms[code];
      }
      await this.ctx.storage.put('rooms', rooms);
      return new Response('ok');
    }
    return new Response('not found', { status: 404 });
  }
}

// ---------------------------------------------------------------- sala

export class Room {
  constructor(ctx, env) {
    this.ctx = ctx;
    this.env = env;
  }

  async load() {
    return (await this.ctx.storage.get('state')) || null;
  }

  async save(state) {
    await this.ctx.storage.put('state', state);
  }

  sockets() {
    return this.ctx.getWebSockets();
  }

  members() {
    return this.sockets()
      .map(ws => ws.deserializeAttachment())
      .filter(Boolean);
  }

  publicState(state) {
    const members = this.members();
    return {
      code: state.code,
      name: state.name,
      maxPlayers: state.maxPlayers,
      isPublic: state.isPublic,
      hostPeer: state.hostPeer,
      levelId: state.levelId,
      levelName: state.levelName || '',
      phase: state.phase, // lobby | preparing | playing | results
      matchId: state.matchId,
      startAt: state.startAt,
      winner: state.winner,
      collision: cleanCollision(state.collision),
      players: members.map(m => ({
        peer: m.peer,
        name: m.name,
        host: m.peer === state.hostPeer,
        ready: state.phase === 'preparing' ? state.ready.includes(m.peer) : undefined,
        inMatch: state.participants.includes(m.peer)
      }))
    };
  }

  send(ws, message) {
    try { ws.send(JSON.stringify(message)); } catch { /* socket cerrado */ }
  }

  broadcast(message, onlyPeers = null) {
    const text = JSON.stringify(message);
    for (const ws of this.sockets()) {
      const m = ws.deserializeAttachment();
      if (!m || (onlyPeers && !onlyPeers.includes(m.peer))) continue;
      try { ws.send(text); } catch { /* socket cerrado */ }
    }
  }

  async publish(state) {
    await this.save(state);
    this.broadcast({ type: 'room', room: this.publicState(state) });
    await this.updateDirectory(state);
  }

  async updateDirectory(state, remove = false) {
    const directory = this.env.DIRECTORY.get(this.env.DIRECTORY.idFromName('global'));
    const members = this.members();
    const host = members.find(m => m.peer === state.hostPeer);
    const info = remove || !state.isPublic || members.length === 0
      ? { code: state.code, remove: true }
      : {
        code: state.code,
        name: state.name,
        host: host?.name || '',
        players: members.length,
        maxPlayers: state.maxPlayers,
        phase: state.phase
      };
    try {
      await directory.fetch('https://do/update', { method: 'POST', body: JSON.stringify(info) });
    } catch { /* el directorio es solo informativo */ }
  }

  async fetch(request) {
    const url = new URL(request.url);

    if (url.pathname === '/init' && request.method === 'POST') {
      const body = await request.json();
      const existing = await this.load();
      if (existing) return new Response('exists', { status: 409 });
      const maxPlayers = Math.max(2, Math.min(MAX_PLAYERS_LIMIT, Number(body.maxPlayers) || 4));
      await this.save({
        code: body.code,
        name: body.name,
        hostToken: body.hostToken,
        isPublic: !!body.isPublic,
        maxPlayers,
        hostPeer: null,
        levelId: '',
        phase: 'lobby',
        matchId: 0,
        startAt: 0,
        participants: [],
        ready: [],
        winner: null,
        collision: cleanCollision(body.collision),
        createdAt: Date.now()
      });
      return new Response('ok');
    }

    // Conexion WebSocket de un jugador
    const state = await this.load();
    if (!state) return json({ error: 'La sala no existe' }, 404);

    const peer = String(url.searchParams.get('peer') || '').slice(0, 64);
    if (!peer) return json({ error: 'Falta peer' }, 400);
    const name = cleanName(url.searchParams.get('name'));
    const token = url.searchParams.get('token') || '';

    const members = this.members();
    const rejoining = members.some(m => m.peer === peer);
    if (!rejoining && members.length >= state.maxPlayers) return json({ error: 'La sala esta llena' }, 409);

    // Si el mismo jugador se reconecta, cerramos su socket anterior.
    for (const ws of this.sockets()) {
      const m = ws.deserializeAttachment();
      if (m?.peer === peer) {
        ws.serializeAttachment(null);
        try { ws.close(4000, 'Reconectado en otra conexion'); } catch { /* ya cerrado */ }
      }
    }

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair);
    this.ctx.acceptWebSocket(server);
    server.serializeAttachment({ peer, name, joinedAt: Date.now() });

    if (token && token === state.hostToken) state.hostPeer = peer;
    if (!state.hostPeer) state.hostPeer = peer;

    this.send(server, { type: 'welcome', you: peer, server: Date.now() });
    await this.publish(state);
    return new Response(null, { status: 101, webSocket: client });
  }

  async webSocketMessage(ws, raw) {
    const me = ws.deserializeAttachment();
    if (!me) return;
    let msg;
    try { msg = JSON.parse(typeof raw === 'string' ? raw : new TextDecoder().decode(raw)); } catch { return; }

    if (msg.type === 'ping') {
      this.send(ws, { type: 'pong', t: msg.t, server: Date.now() });
      return;
    }

    const state = await this.load();
    if (!state) return;
    const isHost = me.peer === state.hostPeer;

    switch (msg.type) {
      case 'setLevel': {
        if (!isHost) return this.send(ws, { type: 'error', code: 'hostOnlyLevel', message: 'Solo el anfitrion elige el nivel' });
        if (state.phase !== 'lobby') return this.send(ws, { type: 'error', code: 'waitMatch', message: 'Espera a que termine la partida' });
        const levelId = String(msg.levelId || '').trim();
        if (!LEVEL_ID_RE.test(levelId)) return this.send(ws, { type: 'error', code: 'invalidLevel', message: 'ID de nivel invalido' });
        state.levelId = levelId;
        await this.publish(state);
        return;
      }

      case 'setName': {
        const name = cleanName(msg.name);
        ws.serializeAttachment({ ...me, name });
        await this.publish(state);
        return;
      }

      case 'setCollision': {
        if (!isHost) return this.send(ws, { type: 'error', code: 'hostOnlyCollision', message: 'Solo el anfitrion cambia la colision' });
        // Durante una partida no se cambia: todos juegan con las mismas reglas de principio a fin.
        if (state.phase !== 'lobby') return this.send(ws, { type: 'error', code: 'waitMatch', message: 'Espera a que termine la partida' });
        state.collision = cleanCollision({ ...cleanCollision(state.collision), ...(msg.collision || {}) });
        await this.publish(state);
        return;
      }

      case 'setMaxPlayers': {
        if (!isHost) return;
        state.maxPlayers = Math.max(Math.max(2, this.members().length), Math.min(MAX_PLAYERS_LIMIT, Number(msg.maxPlayers) || state.maxPlayers));
        await this.publish(state);
        return;
      }

      case 'kick': {
        if (!isHost || msg.peer === me.peer) return;
        for (const other of this.sockets()) {
          const m = other.deserializeAttachment();
          if (m?.peer === msg.peer) {
            other.serializeAttachment(null);
            try { other.close(4001, 'Expulsado por el anfitrion'); } catch { /* ya cerrado */ }
          }
        }
        await this.dropPeer(state, msg.peer);
        return;
      }

      case 'start': {
        if (!isHost) return this.send(ws, { type: 'error', code: 'hostOnlyStart', message: 'Solo el anfitrion puede iniciar' });
        if (state.phase !== 'lobby') return;
        if (msg.levelId !== undefined) {
          const levelId = String(msg.levelId || '').trim();
          if (!LEVEL_ID_RE.test(levelId)) return this.send(ws, { type: 'error', code: 'invalidLevel', message: 'ID de nivel invalido' });
          state.levelId = levelId;
          state.levelName = String(msg.levelName || '').slice(0, 80);
        }
        if (!state.levelId) return this.send(ws, { type: 'error', code: 'noLevel', message: 'Elige un nivel primero' });
        let snapshot = null;
        if (msg.snapshot !== undefined && msg.snapshot !== null) {
          if (typeof msg.snapshot !== 'object' || JSON.stringify(msg.snapshot).length > SNAPSHOT_MAX) {
            return this.send(ws, { type: 'error', code: 'levelTooBig', message: 'Nivel demasiado grande' });
          }
          snapshot = msg.snapshot;
        }
        state.phase = 'preparing';
        state.matchId += 1;
        state.participants = this.members().map(m => m.peer);
        state.ready = [];
        state.winner = null;
        state.startAt = 0;
        await this.ctx.storage.setAlarm(Date.now() + READY_TIMEOUT_MS);
        await this.publish(state);
        // El nivel no se guarda: solo se reenvia una vez a los participantes.
        this.broadcast({
          type: 'prepare', matchId: state.matchId, levelId: state.levelId,
          levelName: state.levelName || '', snapshot, hostPeer: state.hostPeer,
          collision: cleanCollision(state.collision)
        }, state.participants);
        return;
      }

      case 'ready': {
        if (state.phase !== 'preparing' || msg.matchId !== state.matchId) return;
        if (!state.participants.includes(me.peer) || state.ready.includes(me.peer)) return;
        state.ready.push(me.peer);
        if (state.participants.every(p => state.ready.includes(p))) await this.go(state);
        else await this.publish(state);
        return;
      }

      case 'finish': {
        // Si no cuenta, se lo decimos al jugador (queda en su mp_lobby.log).
        const reject = reason => this.send(ws, { type: 'finishRejected', reason, phase: state.phase, matchId: state.matchId, yourMatchId: msg.matchId });
        if (state.phase !== 'playing') return reject('notPlaying');
        if (msg.matchId !== state.matchId) return reject('otherMatch');
        if (!state.participants.includes(me.peer)) return reject('notParticipant');
        if (state.winner) return reject('alreadyWon');
        if (Date.now() < state.startAt) return reject('beforeStart'); // nadie puede ganar antes de la salida
        state.winner = { peer: me.peer, name: me.name, time: Date.now() - state.startAt };
        state.phase = 'results';
        await this.ctx.storage.setAlarm(Date.now() + RESULTS_MS);
        await this.publish(state);
        this.broadcast({ type: 'winner', matchId: state.matchId, peer: me.peer, name: me.name, time: state.winner.time });
        return;
      }

      case 'abort': {
        if (!isHost || state.phase === 'lobby') return;
        await this.backToLobby(state);
        return;
      }
    }
  }

  // Todos listos (o se acabo la espera): salida simultanea.
  async go(state) {
    // Quien no llego a cargar queda fuera de esta partida.
    state.participants = state.participants.filter(p => state.ready.includes(p));
    if (state.participants.length === 0) return this.backToLobby(state);
    state.phase = 'playing';
    state.startAt = Date.now() + COUNTDOWN_MS;
    await this.ctx.storage.deleteAlarm();
    await this.publish(state);
    this.broadcast({ type: 'go', matchId: state.matchId, startAt: state.startAt }, state.participants);
  }

  async backToLobby(state) {
    state.phase = 'lobby';
    state.participants = [];
    state.ready = [];
    state.startAt = 0;
    await this.ctx.storage.deleteAlarm();
    await this.publish(state);
    this.broadcast({ type: 'lobby' });
  }

  async alarm() {
    const state = await this.load();
    if (!state) return;
    if (state.phase === 'preparing') await this.go(state);
    else if (state.phase === 'results') await this.backToLobby(state);
  }

  async dropPeer(state, peer) {
    const remaining = this.members().filter(m => m.peer !== peer);
    if (remaining.length === 0) {
      await this.updateDirectory(state, true);
      await this.ctx.storage.deleteAll();
      return;
    }
    if (state.hostPeer === peer) state.hostPeer = remaining[0].peer; // el siguiente pasa a ser anfitrion
    state.participants = state.participants.filter(p => p !== peer);
    state.ready = state.ready.filter(p => p !== peer);
    if (state.phase === 'preparing' && state.participants.length > 0 &&
      state.participants.every(p => state.ready.includes(p))) {
      await this.go(state);
      return;
    }
    if ((state.phase === 'preparing' || state.phase === 'playing') && state.participants.length === 0) {
      await this.backToLobby(state);
      return;
    }
    await this.publish(state);
  }

  async webSocketClose(ws) {
    const me = ws.deserializeAttachment();
    ws.serializeAttachment(null);
    if (!me) return;
    const state = await this.load();
    if (state) await this.dropPeer(state, me.peer);
  }

  async webSocketError(ws) {
    await this.webSocketClose(ws);
  }
}
