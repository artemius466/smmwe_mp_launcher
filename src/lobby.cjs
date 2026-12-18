// Salas: conexion con el servidor (WebSocket) y con el plugin del juego (TCP local).
//
//   servidor de salas  <--WebSocket-->  launcher  <--127.0.0.1:47391-->  mp_collision.dll
//
// El plugin captura el nivel en el que entra el anfitrion (mp_level_snapshot.json),
// el launcher lo envia al servidor, y en los demas lo deja en mp_level_snapshot_in.json
// para que el plugin lo cargue. La hora de salida llega en hora del servidor y aqui
// se convierte a "dentro de N ms" con la diferencia de reloj medida por ping/pong.

const net = require('node:net');
const path = require('node:path');
const { appendFile, mkdir, readFile, writeFile } = require('node:fs/promises');
const { randomUUID } = require('node:crypto');
const { loadIdentity, saveIdentity } = require('./identity.cjs');

const DEFAULT_SERVER = 'https://salas.smmwe-salas.workers.dev';
const BRIDGE_PORT = 47391;
const LANGS = ['es', 'en', 'pt', 'ru'];

// Opciones de colision de la sala (las elige el anfitrion):
//   enabled     colision entre jugadores
//   startGrace  sin colision los primeros 5 s despues de "YA!"
//   pipesDoors  sin colision cerca de tuberias y puertas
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

function parseSettings(text) {
    const settings = {};
    for (const line of text.split(/\r?\n/)) {
        const eq = line.indexOf('=');
        if (eq > 0) settings[line.slice(0, eq).trim()] = line.slice(eq + 1).trim();
    }
    return settings;
}

class Lobby {
    constructor({ gameDir, serverUrl = process.env.SMMWE_LOBBY_URL || DEFAULT_SERVER, onState, bridgePort = BRIDGE_PORT, identityFile = null }) {
        this.gameDir = gameDir;
        this.bridgePort = bridgePort;
        this.identityFile = identityFile;
        this.nameFromGame = false;
        this.lang = 'es';
        this.serverUrl = serverUrl.replace(/\/+$/, '');
        this.onState = onState;
        this.peer = randomUUID();
        this.name = 'Jugador';
        this.ws = null;
        this.room = null;          // estado publico de la sala (del servidor)
        this.code = null;
        this.hostToken = null;
        this.clockOffset = 0;      // hora_servidor - hora_local
        this.bestRtt = Infinity;
        this.pluginSocket = null;
        this.pluginBuffer = '';
        this.matchId = 0;
        this.pendingCapture = null;
        this.matchCollision = null; // opciones fijadas al empezar la partida actual
        this.message = null;
        this.leaving = false;
        this.reconnectTimer = null;
        this.syncTimer = null;
    }

    // Registro en mp_lobby.log (junto al juego) para poder comparar las dos PC.
    log(text) {
        const d = new Date();
        const stamp = d.toTimeString().slice(0, 8) + '.' + String(d.getMilliseconds()).padStart(3, '0');
        this.logQueue = (this.logQueue || Promise.resolve())
            .then(() => appendFile(path.join(this.gameDir, 'mp_lobby.log'), `[${stamp}] ${text}\n`))
            .catch(() => {});
    }

    async init() {
        try { await writeFile(path.join(this.gameDir, 'mp_lobby.log'), ''); } catch { /* sin permisos */ }
        // Nombre provisional: el del mod. En cuanto el juego conecta, usamos el usuario
        // con el que iniciaste sesion en los niveles mundiales.
        try {
            const settings = parseSettings(await readFile(path.join(this.gameDir, 'multiplayer_settings.cfg'), 'utf8'));
            if (settings.Username) this.name = settings.Username.slice(0, 24);
            // Idioma inicial: el del mod (Language=es/en/pt...)
            const modLang = String(settings.Language || '').toLowerCase().slice(0, 2);
            if (LANGS.includes(modLang)) this.lang = modLang;
        } catch { /* sin configuracion del mod */ }

        // Identidad de la sala: propia de esta PC (no se copia con la carpeta del juego).
        // Antes se usaba MyPeerID del mod, pero al copiar el juego a otra PC las dos
        // tenian el mismo y el servidor las trataba como el mismo jugador.
        if (this.identityFile) {
            this.identity = await loadIdentity(this.identityFile);
            this.peer = this.identity.peer;
            if (this.identity.gameUser) this.name = this.identity.gameUser;
            if (LANGS.includes(this.identity.lang)) this.lang = this.identity.lang;
        }
        this.startBridge();
        this.emit();
    }

    // ------------------------------------------------------------ estado para la UI

    get isHost() {
        return !!this.room && this.room.hostPeer === this.peer;
    }

    snapshot() {
        return {
            me: { peer: this.peer, name: this.name, fromGame: this.nameFromGame },
            server: this.serverUrl,
            connected: !!this.ws && this.ws.readyState === WebSocket.OPEN,
            plugin: !!this.pluginSocket,
            room: this.room,
            isHost: this.isHost,
            lang: this.lang,
            message: this.message
        };
    }

    emit() {
        this.onState?.(this.snapshot());
        this.sendModeToPlugin();
    }

    // Los mensajes van como clave + datos; la ventana los traduce al idioma elegido.
    setMessage(key, params = {}) {
        this.message = key ? { key, params } : null;
        this.emit();
    }

    async setLanguage(lang) {
        if (!LANGS.includes(lang)) return;
        this.lang = lang;
        if (this.identityFile && this.identity) {
            this.identity.lang = lang;
            await saveIdentity(this.identityFile, this.identity);
        }
        this.emit();
    }

    // ------------------------------------------------------------ servidor: HTTP

    async listRooms() {
        const res = await fetch(`${this.serverUrl}/rooms`);
        if (!res.ok) throw new Error('listFailed');
        return (await res.json()).rooms || [];
    }

    async createRoom({ name, maxPlayers, isPublic }) {
        const res = await fetch(`${this.serverUrl}/rooms`, {
            method: 'POST',
            headers: { 'content-type': 'application/json' },
            // La sala nueva empieza con las opciones de colision que usaste la ultima vez.
            body: JSON.stringify({ name, maxPlayers, public: isPublic, collision: cleanCollision(this.identity?.collision) })
        });
        const data = await res.json();
        if (!res.ok) throw new Error('createFailed');
        this.hostToken = data.hostToken;
        await this.joinRoom(data.code);
        return data.code;
    }

    // ------------------------------------------------------------ servidor: WebSocket

    joinRoom(code) {
        code = String(code || '').trim().toUpperCase();
        if (!/^[A-Z0-9]{6}$/.test(code)) return Promise.reject(new Error('invalidCode'));
        this.leaving = false;
        this.code = code;
        return this.connect();
    }

    connect() {
        clearTimeout(this.reconnectTimer);
        const params = new URLSearchParams({ peer: this.peer, name: this.name });
        if (this.hostToken) params.set('token', this.hostToken);
        const url = `${this.serverUrl.replace(/^http/, 'ws')}/rooms/${this.code}/ws?${params}`;

        return new Promise((resolve, reject) => {
            const ws = new WebSocket(url);
            let opened = false;
            this.ws = ws;

            ws.addEventListener('open', () => {
                opened = true;
                this.log(`conectado a la sala ${this.code}`);
                this.setMessage(null);
                this.syncClock();
                clearInterval(this.syncTimer);
                this.syncTimer = setInterval(() => this.syncClock(), 30_000);
                resolve();
            });
            ws.addEventListener('message', event => {
                let msg;
                try { msg = JSON.parse(event.data); } catch { return; }
                this.onServerMessage(msg);
            });
            ws.addEventListener('close', event => {
                this.log(`conexion con el servidor cerrada (codigo ${event.code})`);
                if (this.ws !== ws) return;
                this.ws = null;
                clearInterval(this.syncTimer);
                if (!opened) {
                    this.code = null;
                    this.room = null;
                    this.emit();
                    reject(new Error('joinFailed'));
                    return;
                }
                if (this.leaving || event.code === 4001 || event.code === 4000) {
                    if (event.code === 4001) this.message = { key: 'kicked', params: {} };
                    if (event.code === 4000) this.message = { key: 'duplicateSession', params: {} };
                    this.resetRoom();
                    return;
                }
                // Conexion perdida: reintentamos con el mismo id (el servidor nos reconoce).
                this.setMessage('reconnecting');
                this.reconnectTimer = setTimeout(() => this.connect().catch(() => this.resetRoom()), 2000);
            });
            ws.addEventListener('error', () => { /* el cierre se gestiona en "close" */ });
        });
    }

    send(message) {
        const open = this.ws && this.ws.readyState === WebSocket.OPEN;
        if (message.type !== 'ping') {
            const brief = message.snapshot ? { ...message, snapshot: '(nivel)' } : message;
            this.log(`${open ? '' : 'NO ENVIADO (sin conexion) '}-> servidor ${JSON.stringify(brief)}`);
        }
        if (open) this.ws.send(JSON.stringify(message));
    }

    leaveRoom() {
        this.leaving = true;
        try { this.ws?.close(1000, 'Salir'); } catch { /* ya cerrado */ }
        this.resetRoom();
    }

    resetRoom() {
        clearTimeout(this.reconnectTimer);
        clearInterval(this.syncTimer);
        this.ws = null;
        this.room = null;
        this.code = null;
        this.hostToken = null;
        this.pendingCapture = null;
        this.matchCollision = null;
        this.toPlugin({ type: 'cancel' });
        this.emit();
    }

    setMaxPlayers(maxPlayers) { this.send({ type: 'setMaxPlayers', maxPlayers }); }

    // Solo el anfitrion y solo en la sala: durante una carrera las reglas no cambian.
    async setCollision(changes) {
        if (!this.isHost || this.room?.phase !== 'lobby') throw new Error('server.waitMatch');
        const collision = cleanCollision({ ...cleanCollision(this.room.collision), ...(changes || {}) });
        this.send({ type: 'setCollision', collision });
        if (this.identityFile && this.identity) {
            this.identity.collision = collision;
            await saveIdentity(this.identityFile, this.identity);
        }
    }

    // Opciones que usa el juego ahora: las de la partida en curso o, en la sala, las actuales.
    currentCollision() {
        const inMatch = ['preparing', 'playing', 'results'].includes(this.room?.phase);
        return cleanCollision(inMatch && this.matchCollision ? this.matchCollision : this.room?.collision);
    }
    kick(peer) { this.send({ type: 'kick', peer }); }
    abort() { this.send({ type: 'abort' }); }

    syncClock() {
        this.bestRtt = Infinity;
        for (let i = 0; i < 5; i++) setTimeout(() => this.send({ type: 'ping', t: Date.now() }), i * 250);
    }

    async onServerMessage(msg) {
        if (msg.type !== 'pong') {
            const brief = { ...msg };
            if (brief.snapshot) brief.snapshot = `(${JSON.stringify(brief.snapshot).length} bytes)`;
            if (brief.room) brief.room = `${brief.room.phase} ${brief.room.players?.length} jugadores, anfitrion=${brief.room.hostPeer === this.peer ? 'yo' : 'otro'}`;
            this.log(`servidor -> ${JSON.stringify(brief)}`);
        }
        switch (msg.type) {
            case 'pong': {
                const now = Date.now();
                const rtt = now - msg.t;
                if (rtt < this.bestRtt) {
                    this.bestRtt = rtt;
                    this.clockOffset = msg.server - (msg.t + rtt / 2);
                }
                return;
            }
            case 'room': {
                const before = this.room?.phase;
                this.room = msg.room;
                if (msg.room.phase === 'lobby') this.matchCollision = null;
                if (before === 'results' && msg.room.phase === 'lobby') this.message = null;
                this.emit();
                if (msg.room.phase === 'lobby' && this.pendingCapture && this.isHost) {
                    const queued = this.pendingCapture;
                    this.pendingCapture = null;
                    this.keepFrozenUntil = Date.now() + 3000; // el "lobby" que llega justo despues no descongela
                    await this.onPluginMessage(queued);
                }
                return;
            }
            case 'error':
                // Si el servidor rechazo el inicio, el anfitrion no se queda congelado.
                if (this.isHost && this.room?.phase === 'lobby') this.toPlugin({ type: 'cancel' });
                this.setMessage(msg.code ? `server.${msg.code}` : 'serverError', { text: msg.message });
                return;
            case 'prepare':
                this.matchId = msg.matchId;
                // Servidor antiguo sin "collision": se usan las de la sala.
                this.matchCollision = cleanCollision(msg.collision || this.room?.collision);
                this.log(`colision de la partida: ${JSON.stringify(this.matchCollision)}`);
                this.sendModeToPlugin();
                if (msg.hostPeer === this.peer) {
                    // El anfitrion ya esta dentro del nivel, congelado.
                    this.toPlugin({ type: 'load' });
                } else if (msg.snapshot) {
                    await writeFile(path.join(this.gameDir, 'mp_level_snapshot_in.json'), JSON.stringify(msg.snapshot, null, 1));
                    this.toPlugin({ type: 'load' });
                }
                this.setMessage('loadingLevel', { name: msg.levelName || msg.levelId });
                return;
            case 'go': {
                // "at" es la hora de salida en el reloj de esta PC (ms desde 1970). El plugin
                // la usa directamente, asi un tiron del juego al recibir el mensaje no retrasa
                // la salida. "inMs" queda como respaldo.
                const at = Math.round(msg.startAt - this.clockOffset);
                const inMs = Math.max(0, at - Date.now());
                this.toPlugin({ type: 'go', at, inMs: Math.round(inMs) });
                this.setMessage(null);
                return;
            }
            case 'winner':
                this.toPlugin({ type: 'winner', name: msg.name, me: msg.peer === this.peer ? 1 : 0 });
                this.setMessage('victory', { name: msg.name });
                return;
            case 'lobby':
                // Si hay un nivel nuevo del anfitrion en espera, el juego sigue congelado:
                // la nueva carrera empieza enseguida.
                if (!(this.isHost && (this.pendingCapture || Date.now() < (this.keepFrozenUntil || 0)))) this.toPlugin({ type: 'lobby' });
                return;
        }
    }

    // ------------------------------------------------------------ plugin (TCP local)

    startBridge() {
        this.bridge = net.createServer(socket => {
            if (this.pluginSocket) this.pluginSocket.destroy();
            this.pluginSocket = socket;
            this.pluginBuffer = '';
            socket.setEncoding('utf8');
            socket.setNoDelay(true);
            socket.on('data', chunk => {
                this.pluginBuffer += chunk;
                let nl;
                while ((nl = this.pluginBuffer.indexOf('\n')) >= 0) {
                    const line = this.pluginBuffer.slice(0, nl).trim();
                    this.pluginBuffer = this.pluginBuffer.slice(nl + 1);
                    if (!line) continue;
                    try { this.onPluginMessage(JSON.parse(line)); } catch (error) { console.error('plugin:', error); }
                }
            });
            const gone = () => {
                if (this.pluginSocket === socket) {
                    this.pluginSocket = null;
                    this.emit();
                }
            };
            socket.on('close', gone);
            socket.on('error', gone);
            if (this.message?.key === 'pluginNotLoaded') this.message = null;
            this.emit();
        });
        this.bridge.on('error', error => console.error('bridge:', error));
        this.bridge.listen(this.bridgePort, '127.0.0.1');
    }

    toPlugin(message) {
        if (message.type !== 'mode') this.log(`${this.pluginSocket ? '' : 'NO ENVIADO (juego sin conectar) '}-> juego ${JSON.stringify(message)}`);
        if (this.pluginSocket) this.pluginSocket.write(JSON.stringify(message) + '\n');
    }

    sendModeToPlugin() {
        const collision = this.currentCollision();
        this.toPlugin({
            type: 'mode',
            inRoom: this.room ? 1 : 0,
            host: this.isHost ? 1 : 0,
            // En "results" tambien: el siguiente nivel del Desafio se encola y arranca
            // en cuanto la sala vuelve a "lobby".
            canStart: this.isHost && ['lobby', 'results'].includes(this.room?.phase) ? 1 : 0,
            lang: this.lang,
            // Colision: solo cuenta dentro de una sala; fuera, el juego usa mp_collision.cfg.
            colOn: collision.enabled ? 1 : 0,
            colGrace: collision.startGrace ? 1 : 0,
            colPipes: collision.pipesDoors ? 1 : 0
        });
    }

    async onPluginMessage(msg) {
        this.log(`juego -> ${JSON.stringify(msg)}`);
        switch (msg.type) {
            case 'hello':
                this.emit();
                return;
            case 'profile': {
                // Usuario de la cuenta del juego (global.uss)
                const name = String(msg.name || '').replace(/[\u0000-\u001f]/g, '').trim().slice(0, 24);
                if (!name || name === this.name) return;
                this.name = name;
                this.nameFromGame = true;
                this.send({ type: 'setName', name });
                this.emit();
                // Se guarda para usarlo tambien como nombre dentro del nivel la proxima vez.
                if (this.identityFile && this.identity && this.identity.gameUser !== name) {
                    this.identity.gameUser = name;
                    await saveIdentity(this.identityFile, this.identity);
                    if (!msg.silent) this.setMessage('nameSaved');
                }
                return;
            }
            case 'captured': {
                // El anfitrion entro a un nivel: lo enviamos a toda la sala.
                if (!this.isHost || !this.room) {
                    this.toPlugin({ type: 'release' });
                    return;
                }
                const phase = this.room.phase;
                if (phase === 'results') {
                    // Aun se muestran los resultados: arrancara al volver a la sala.
                    this.pendingCapture = msg;
                    return;
                }
                if (phase === 'preparing' || phase === 'playing') {
                    if (msg.levelId === this.room.levelId) {
                        this.toPlugin({ type: 'release' }); // mismo nivel: la carrera sigue
                        return;
                    }
                    // El anfitrion cambio de nivel en plena carrera (Skip del Desafio, etc.):
                    // se cancela la carrera actual y la nueva arranca al volver a "lobby".
                    this.log(`el anfitrion cambio de nivel durante la carrera (${this.room.levelId} -> ${msg.levelId})`);
                    this.pendingCapture = msg;
                    this.abort();
                    return;
                }
                if (phase !== 'lobby') {
                    this.toPlugin({ type: 'release' });
                    return;
                }
                let snapshot;
                try {
                    snapshot = JSON.parse(await readFile(path.join(this.gameDir, 'mp_level_snapshot.json'), 'utf8'));
                } catch {
                    this.setMessage('captureReadFailed');
                    this.toPlugin({ type: 'cancel' });
                    return;
                }
                this.send({ type: 'start', levelId: msg.levelId, levelName: msg.levelName, snapshot });
                return;
            }
            case 'loaded':
                this.send({ type: 'ready', matchId: this.matchId });
                return;
            case 'goal':
                this.send({ type: 'finish', matchId: this.matchId });
                return;
            case 'leftLevel':
                // Si el anfitrion abandona el nivel antes de terminar, se cancela para todos.
                if (this.isHost && (this.room?.phase === 'preparing' || this.room?.phase === 'playing')) this.abort();
                return;
        }
    }

    warnIfPluginMissing() {
        if (this.pluginSocket) return;
        this.log('el plugin del juego no se conecto en 30 s');
        this.setMessage('pluginNotLoaded');
    }

    close() {
        this.leaveRoom();
        this.bridge?.close();
    }
}

module.exports = { Lobby };
