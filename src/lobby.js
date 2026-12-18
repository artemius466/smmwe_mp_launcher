// Ventana de salas. Toda la red la hace el proceso principal (lobby.cjs);
// aqui solo se muestra el estado y se envian acciones.
const $ = selector => document.querySelector(selector);
let state = null;
let listTimer = null;
let lang = 'es';

function t(key, params = {}) {
    const table = window.I18N[lang] || window.I18N.es;
    const text = table[key] ?? window.I18N.es[key] ?? key;
    return text.replace(/\{(\w+)\}/g, (_, k) => params[k] ?? '');
}

function applyStaticTexts() {
    document.documentElement.lang = lang;
    for (const node of document.querySelectorAll('[data-i18n]')) node.textContent = t(node.dataset.i18n);
    $('#lang').value = lang;
}

function el(tag, attrs = {}, ...children) {
    const node = document.createElement(tag);
    for (const [key, value] of Object.entries(attrs)) {
        if (key === 'class') node.className = value;
        else if (key.startsWith('on')) node.addEventListener(key.slice(2), value);
        else node.setAttribute(key, value);
    }
    for (const child of children) {
        if (child !== null && child !== undefined) node.append(child);
    }
    return node;
}

async function act(name, arg) {
    const res = await window.lobby.action(name, arg);
    if (!res.ok) showMessage({ key: res.error });
    return res;
}

// message: {key, params} (del proceso principal) o null
function showMessage(message) {
    const box = $('#message');
    const text = message ? t(message.key, message.params) : '';
    box.textContent = text;
    box.hidden = !text;
}

// ---------------------------------------------------------------- lista de salas

async function refreshList() {
    const res = await window.lobby.action('list');
    const list = $('#room-list');
    list.replaceChildren();
    const rooms = res.ok ? res.result : [];
    $('#room-list-empty').hidden = rooms.length > 0;
    $('#room-list-empty').textContent = res.ok ? t('noRooms') : t('serverUnreachable');

    for (const room of rooms) {
        const full = room.players >= room.maxPlayers;
        const busy = room.phase !== 'lobby';
        list.append(el('li', {},
            el('div', { class: 'info' },
                el('div', { class: 'name' }, room.name),
                el('div', { class: 'sub' }, `${t('roomHost', { name: room.host || '—' })} · ${room.players}/${room.maxPlayers}${busy ? ' · ' + t('inMatch') : ''}`)
            ),
            el('button', {
                class: 'small', type: 'button',
                ...(full ? { disabled: '' } : {}),
                onclick: () => joinRoom(room.code)
            }, full ? t('full') : t('join'))
        ));
    }
}

async function joinRoom(code) {
    showMessage(null);
    await act('join', code);
}

$('#create-form').addEventListener('submit', async event => {
    event.preventDefault();
    showMessage(null);
    await act('create', {
        name: $('#create-name').value.trim(),
        maxPlayers: Number($('#create-max').value),
        isPublic: $('#create-public').checked
    });
});

$('#join-form').addEventListener('submit', event => {
    event.preventDefault();
    joinRoom($('#join-code').value);
});

$('#refresh').addEventListener('click', refreshList);

// ---------------------------------------------------------------- dentro de la sala

function helpText(room, isHost) {
    const level = room.levelName || room.levelId;
    switch (room.phase) {
        case 'lobby':
            return t(isHost ? 'help.lobbyHost' : 'help.lobbyGuest');
        case 'preparing': {
            const inMatch = room.players.filter(p => p.inMatch);
            return t('help.preparing', { level, ready: inMatch.filter(p => p.ready).length, total: inMatch.length });
        }
        case 'playing':
            return t('help.playing', { level });
        case 'results':
            return room.winner
                ? t('help.results', { name: room.winner.name, time: (room.winner.time / 1000).toFixed(2) })
                : t('help.resultsNoWinner');
        default:
            return '';
    }
}

function renderRoom() {
    const { room, isHost, me } = state;
    $('#room-name').textContent = room.name;
    $('#room-code').textContent = room.code;
    const phase = $('#room-phase');
    phase.textContent = t(`phase.${room.phase}`);
    phase.className = `phase ${room.phase}`;
    $('#room-help').textContent = helpText(room, isHost);
    $('#player-count').textContent = `${room.players.length}/${room.maxPlayers}`;

    // Maximo de jugadores (solo anfitrion)
    const maxWrap = $('#max-wrap');
    maxWrap.hidden = !isHost;
    if (isHost) {
        const select = $('#room-max');
        const options = [2, 3, 4, 5, 6, 8, 10, 12, 16].filter(n => n >= room.players.length);
        if (select.dataset.key !== `${options.join(',')}|${room.maxPlayers}`) {
            select.replaceChildren(...options.map(n => el('option', n === room.maxPlayers ? { selected: '' } : {}, String(n))));
            select.dataset.key = `${options.join(',')}|${room.maxPlayers}`;
        }
    }

    const list = $('#players');
    list.replaceChildren(...room.players.map(p => el('li', {},
        el('div', { class: 'info' },
            el('div', { class: 'name' }, p.name + (p.peer === me.peer ? ' ' + t('you') : ''))
        ),
        p.host ? el('span', { class: 'tag host' }, t('host')) : null,
        room.phase === 'preparing' && p.inMatch ? el('span', { class: `tag ${p.ready ? 'ready' : 'wait'}` }, p.ready ? t('ready') : t('loading')) : null,
        room.phase !== 'lobby' && !p.inMatch ? el('span', { class: 'tag' }, t('waiting')) : null,
        isHost && !p.host ? el('button', { class: 'small', type: 'button', onclick: () => act('kick', p.peer) }, t('kick')) : null
    )));

    $('#abort').hidden = !(isHost && (room.phase === 'preparing' || room.phase === 'playing'));
    renderCollision(room, isHost);
}

// Opciones de colision: las cambia el anfitrion en la sala; durante la partida se ven
// pero quedan bloqueadas, para que todos jueguen con las mismas reglas.
const COLLISION_DEFAULTS = { enabled: true, startGrace: true, pipesDoors: true };
const COLLISION_INPUTS = { enabled: '#col-enabled', startGrace: '#col-grace', pipesDoors: '#col-pipes' };
let collisionBusy = false;
let collisionPending = null;

function renderCollision(room, isHost) {
    const collision = { ...COLLISION_DEFAULTS, ...(room.collision || {}) };
    if (collisionPending && collision[collisionPending.key] === collisionPending.value) {
        collisionPending = null;
        collisionBusy = false;
    }
    const editable = isHost && room.phase === 'lobby' && !collisionBusy;
    for (const [key, selector] of Object.entries(COLLISION_INPUTS)) {
        const input = $(selector);
        if (!collisionBusy) input.checked = !!collision[key]; // mientras se envia, se ve lo que marcaste
        // Las dos opciones de abajo solo tienen sentido con la colision activada.
        input.disabled = !editable || (key !== 'enabled' && !collision.enabled);
    }
    const note = !isHost ? 'collision.noteGuest' : room.phase !== 'lobby' ? 'collision.noteLocked' : '';
    $('#collision-note').textContent = note ? t(note) : '';
    $('#collision-note').hidden = !note;
}

for (const [key, selector] of Object.entries(COLLISION_INPUTS)) {
    $(selector).addEventListener('change', async event => {
        const value = event.target.checked;
        collisionBusy = true;
        collisionPending = { key, value };
        if (state?.room) renderCollision(state.room, state.isHost);
        await act('setCollision', { [key]: value });
        // La sala confirma el cambio con su nuevo estado; hasta entonces se queda lo marcado.
        // Si el servidor no lo acepta, en 2 s se vuelve a mostrar lo que tiene la sala.
        setTimeout(() => {
            collisionBusy = false;
            if (state?.room) renderCollision(state.room, state.isHost);
        }, 2000);
    });
}

$('#room-max').addEventListener('change', event => act('setMaxPlayers', Number(event.target.value)));
$('#leave').addEventListener('click', () => act('leave'));
$('#abort').addEventListener('click', () => act('abort'));
$('#close').addEventListener('click', () => window.launcher.close());
// Copiar el codigo de la sala para compartirlo (Discord, WhatsApp...).
let copyTimer = null;
$('#copy-code').addEventListener('click', async () => {
    const res = await act('copyCode');
    if (!res.ok || !res.result) return;
    const button = $('#copy-code');
    button.textContent = '✓ ' + t('copyCode');
    button.classList.add('done');
    clearTimeout(copyTimer);
    copyTimer = setTimeout(() => {
        button.textContent = t('copyCode');
        button.classList.remove('done');
    }, 1500);
});

$('#lang').addEventListener('change', event => act('setLanguage', event.target.value));
applyStaticTexts();

// ---------------------------------------------------------------- estado

let lastDefaultName = '';

function render() {
    if (!state) return;
    if (state.lang && state.lang !== lang) {
        lang = state.lang;
        applyStaticTexts();
        if (!state.room) refreshList();
    }
    const badges = $('#badges');
    badges.replaceChildren(
        el('span', { class: `badge ${state.plugin ? 'ok' : 'off'}` }, state.plugin ? t('gameConnected') : t('gameDisconnected')),
        el('span', { class: 'badge', title: state.me.fromGame ? t('nameFromGame') : t('nameFromMod') }, state.me.name)
    );
    showMessage(state.message);

    const inRoom = !!state.room;
    $('#browse').hidden = inRoom;
    $('#room').hidden = !inRoom;
    if (inRoom) {
        renderRoom();
        clearInterval(listTimer);
        listTimer = null;
    } else if (!listTimer) {
        refreshList();
        listTimer = setInterval(refreshList, 5000);
    }
    // Nombre de sala sugerido (se actualiza con el idioma y el usuario, salvo que lo cambies)
    const suggested = t('roomDefaultName', { name: state.me.name }).slice(0, 24);
    const input = $('#create-name');
    if (!input.value || input.value === lastDefaultName) input.value = suggested;
    lastDefaultName = suggested;
}

window.lobby.onState(next => {
    state = next;
    render();
});
act('state').then(res => {
    if (res.ok) {
        state = res.result;
        render();
    }
});
