// Identidad de esta PC, guardada fuera de la carpeta del juego
// (%APPDATA%\SMMWE Multiplayer Launcher\lobby-identity.json), para que copiar el juego
// a otra PC no duplique jugadores:
//   peer       id en el servidor de salas
//   modPeerId  MyPeerID para el mod de SashaAnt (numero de 32 bits, unico por PC)
//   gameUser   usuario de la cuenta del juego (global.uss), para usarlo tambien como
//              nombre dentro del nivel
const path = require('node:path');
const { randomInt, randomUUID } = require('node:crypto');
const { mkdir, readFile, writeFile } = require('node:fs/promises');

async function loadIdentity(file) {
    let data = {};
    try { data = JSON.parse(await readFile(file, 'utf8')); } catch { /* primera vez en esta PC */ }
    let changed = false;
    if (typeof data.peer !== 'string' || data.peer.length < 8) { data.peer = randomUUID(); changed = true; }
    if (!/^\d{6,10}$/.test(String(data.modPeerId || ''))) {
        data.modPeerId = String(randomInt(1_000_000_000, 4_294_967_295));
        changed = true;
    }
    if (changed) await saveIdentity(file, data);
    return data;
}

async function saveIdentity(file, data) {
    await mkdir(path.dirname(file), { recursive: true });
    await writeFile(file, JSON.stringify(data, null, 2));
}

// Ajusta multiplayer_settings.cfg antes de abrir el juego (el mod lo lee al cargarse).
//  - MyPeerID: el de esta PC.
//  - Username: el usuario de la cuenta del juego, salvo que hayas puesto un nombre
//    propio en los ajustes del mod (solo se reemplaza el "PlayerNNNN" automatico).
async function applyModIdentity(gameDir, identity) {
    const file = path.join(gameDir, 'multiplayer_settings.cfg');
    let text;
    try { text = await readFile(file, 'utf8'); } catch { return { changed: false }; }
    const eol = text.includes('\r\n') ? '\r\n' : '\n';
    const lines = text.split(/\r?\n/);
    let changed = false;

    const setKey = (key, value, shouldReplace = () => true) => {
        const i = lines.findIndex(l => l.startsWith(`${key}=`));
        if (i < 0) {
            lines.splice(lines[lines.length - 1] === '' ? lines.length - 1 : lines.length, 0, `${key}=${value}`);
            changed = true;
            return;
        }
        const current = lines[i].slice(key.length + 1).trim();
        if (current !== value && shouldReplace(current)) {
            lines[i] = `${key}=${value}`;
            changed = true;
        }
    };

    setKey('MyPeerID', identity.modPeerId);
    if (identity.gameUser) {
        setKey('Username', identity.gameUser,
            current => !current || /^Player\d*$/i.test(current) || current === identity.lastWrittenUser);
    }
    if (changed) await writeFile(file, lines.join(eol));
    return { changed };
}

module.exports = { loadIdentity, saveIdentity, applyModIdentity };
