const { app, BrowserWindow, ipcMain, Menu, clipboard } = require('electron');
const { existsSync, readFileSync } = require('node:fs');
const { copyFile, mkdir, readFile, unlink } = require('node:fs/promises');
const path = require('node:path');
const { spawn, execFile } = require('node:child_process');
const { Lobby } = require('./lobby.cjs');
const { loadIdentity, saveIdentity, applyModIdentity } = require('./identity.cjs');

const gameDir = app.isPackaged
    ? process.env.PORTABLE_EXECUTABLE_DIR || path.dirname(process.execPath)
    : path.resolve(process.argv[2] || path.join(__dirname, '../SMM_WE_3_5_1'));

let window;
let running = false;
let lobby = null;

function report(state) {
    if (!window || window.isDestroyed()) return;
    window.webContents.send('launcher:status', state);
    window.setProgressBar(state.error ? -1 : (state.progress ?? 200) / 100);
}

async function startGame(gameExe) {
    try {
        await unlink(path.join(gameDir, 'winmm.dll'));
    } catch (error) {
        if (error.code !== 'ENOENT') throw error;
    }

    return new Promise((resolve, reject) => {
        // La consola de YYToolkit solo se abre con ConsoleMode=normal en mp_collision.cfg.
        const env = { ...process.env };
        delete env.YYTK_SHOW_CONSOLE;
        try {
            const cfg = readFileSync(path.join(gameDir, 'mp_collision.cfg'), 'utf8');
            if (/^\s*ConsoleMode\s*=\s*normal\s*$/mi.test(cfg)) env.YYTK_SHOW_CONSOLE = '1';
        } catch { /* sin configuracion: sin consola */ }
        const game = spawn(gameExe, [], { cwd: gameDir, detached: true, stdio: 'ignore', env });
        game.once('error', reject);
        game.once('spawn', () => {
            const pid = game.pid;
            game.unref();
            resolve(pid);
        });
    });
}

function isProcessAlive(pid) {
    try { process.kill(pid, 0); return true; } catch { return false; }
}

function hasMainWindow(pid) {
    return new Promise(resolve => {
        execFile(
            'powershell.exe',
            ['-NoProfile', '-NonInteractive', '-Command',
                `$p = Get-Process -Id ${pid} -ErrorAction SilentlyContinue; if ($p -and $p.MainWindowTitle) { '1' } else { '0' }`],
            { windowsHide: true, timeout: 10_000 },
            (error, stdout) => resolve(!error && stdout.trim() === '1')
        );
    });
}

async function waitUntilInjectable(pid, { timeoutMs = 120_000, pollMs = 1000 } = {}) {
    await new Promise(r => setTimeout(r, 2000));
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
        if (!isProcessAlive(pid)) {
            throw new Error('The game exited before the multiplayer mod could be injected.');
        }
        if (await hasMainWindow(pid)) {
            await new Promise(r => setTimeout(r, 1000));
            return;
        }
        await new Promise(r => setTimeout(r, pollMs));
    }
    throw new Error('Timed out waiting for the game window to appear.');
}

// Add-ons bundled inside the portable .exe (resources\addons) are copied into the
// game folder so the player does not have to install them by hand.
const ADDONS = [
    ['AurieCore.dll', ['mods', 'AurieCore.dll']],
    ['YYToolkit.dll', ['mods', 'aurie', 'YYToolkit.dll']],
    ['mp_collision.dll', ['mods', 'aurie', 'mp_collision.dll']]
];

async function installBundledAddons() {
    if (!app.isPackaged) return;
    const sourceDir = path.join(process.resourcesPath, 'addons');
    if (!existsSync(sourceDir)) return;
    for (const [name, target] of ADDONS) {
        const from = path.join(sourceDir, name);
        const to = path.join(gameDir, ...target);
        if (!existsSync(from)) continue;
        try {
            if (existsSync(to) && (await readFile(from)).equals(await readFile(to))) continue;
            await mkdir(path.dirname(to), { recursive: true });
            await copyFile(from, to);
        } catch (error) {
            console.error(`Couldn’t install add-on ${name}:`, error);
        }
    }
}

async function runLauncher() {
    if (running) return;
    running = true;
    let gamePid = null;

    try {
        const memoryjs = require('memoryjs');
        const { prepareGame } = require('./updater.cjs');
        const { gameExe, version, offline } = await prepareGame(gameDir, report);

        report({
            title: 'Starting SMM:WE',
            detail: offline ? `Offline — multiplayer ${version} installed` : `Multiplayer ${version} is ready`,
            progress: 100
        });

        await installBundledAddons();
        if (existsSync(path.join(gameDir, 'mods', 'AurieCore.dll'))) {
            // MyPeerID unico por PC y usuario del juego como nombre dentro del nivel.
            try {
                const identityFile = path.join(app.getPath('userData'), 'lobby-identity.json');
                const identity = await loadIdentity(identityFile);
                await applyModIdentity(gameDir, identity);
                if (identity.gameUser && identity.lastWrittenUser !== identity.gameUser) {
                    identity.lastWrittenUser = identity.gameUser;
                    await saveIdentity(identityFile, identity);
                }
            } catch (error) {
                console.error('identity:', error);
            }
        }
        gamePid = await startGame(gameExe);

        report({ title: 'Injecting multiplayer mod', detail: 'Waiting for the game to initialize' });
        await waitUntilInjectable(gamePid);

        report({ title: 'Injecting multiplayer mod', detail: 'Loading mod_entrypoint.dll' });
        const dllPath = path.join(gameDir, 'mod_entrypoint.dll');
        // Optional add-ons (player collision): mods\AurieCore.dll loads everything in mods\aurie.
        const aurieCore = path.join(gameDir, 'mods', 'AurieCore.dll');
        const withAddons = existsSync(aurieCore);
        const { handle } = memoryjs.openProcess(gamePid);
        try {
            if (!memoryjs.injectDll(handle, dllPath)) {
                throw new Error('Couldn’t load mod_entrypoint.dll into the game.');
            }
        } finally {
            memoryjs.closeProcess(handle);
        }

        if (withAddons) {
            // Let mod_entrypoint.dll finish installing its own hooks first: if both
            // toolkits initialize at the same moment, YYToolkit can stall during startup.
            const delayMs = Number(process.env.SMMWE_ADDON_DELAY_MS) || 6000;
            report({ title: 'Injecting multiplayer mod', detail: 'Waiting before loading add-ons' });
            await new Promise(resolve => setTimeout(resolve, delayMs));
            if (isProcessAlive(gamePid)) {
                report({ title: 'Injecting multiplayer mod', detail: 'Loading add-ons (AurieCore.dll)' });
                const addonHandle = memoryjs.openProcess(gamePid).handle;
                try {
                    if (!memoryjs.injectDll(addonHandle, aurieCore)) {
                        console.error('Couldn’t load mods\\AurieCore.dll; continuing without add-ons.');
                    }
                } finally {
                    memoryjs.closeProcess(addonHandle);
                }
            }
        }

        report({
            title: 'Multiplayer ready',
            detail: `Mod loaded into PID ${gamePid}${withAddons ? ' (with add-ons)' : ''}`,
            progress: 100
        });

        if (!withAddons) {
            app.quit();
            return;
        }
        // Con el plugin instalado, el launcher se queda abierto como ventana de salas.
        await openLobby(gamePid);
    } catch (error) {
        console.error(error);
        if (gamePid && isProcessAlive(gamePid)) {
            try { process.kill(gamePid); } catch { /* ignore */ }
        }
        const detail = ['EACCES', 'EBUSY', 'EPERM'].includes(error.code)
            ? 'The files are locked or the folder is read-only. Close the game and check the folder permissions before retrying.'
            : error.message;
        report({ title: 'Couldn’t start SMM:WE', detail, error: true });
    } finally {
        running = false;
    }
}

async function openLobby(gamePid) {
    lobby = new Lobby({
        gameDir,
        identityFile: path.join(app.getPath('userData'), 'lobby-identity.json'),
        onState: state => {
            if (window && !window.isDestroyed()) window.webContents.send('lobby:state', state);
        }
    });
    await lobby.init();
    // Si el plugin no conecta en 30 s, YYToolkit no termino de cargar: se avisa en la sala.
    setTimeout(() => lobby.warnIfPluginMissing(), 30_000);
    window.setProgressBar(-1);
    window.setResizable(true);
    window.setMinimumSize(420, 560);
    window.setSize(460, 760);
    window.center();
    await window.loadFile(path.join(__dirname, 'lobby.html'));
    lobby.emit();
    // Al cerrar el juego se cierra tambien el launcher.
    const watch = setInterval(() => {
        if (!isProcessAlive(gamePid)) {
            clearInterval(watch);
            app.quit();
        }
    }, 3000);
}

async function openWindow() {
    Menu.setApplicationMenu(null);
    window = new BrowserWindow({
        title: 'SMM:WE Multiplayer',
        icon: path.join(__dirname, '../logo.png'),
        width: 400,
        height: 300,
        frame: false,
        resizable: false,
        maximizable: false,
        fullscreenable: false,
        backgroundColor: '#dd8e1b',
        show: false,
        webPreferences: {
            preload: path.join(__dirname, 'preload.cjs'),
            contextIsolation: true,
            sandbox: true,
            nodeIntegration: false,
            devTools: !app.isPackaged
        }
    });
    window.webContents.setWindowOpenHandler(() => ({ action: 'deny' }));
    window.webContents.on('will-navigate', event => event.preventDefault());
    const shown = new Promise(resolve => window.once('show', resolve));
    const painted = new Promise(resolve => window.webContents.ipc.once('launcher:painted', resolve));
    window.once('ready-to-show', () => window.show());

    await Promise.all([window.loadFile(path.join(__dirname, 'index.html')), shown, painted]);
    await runLauncher();
}

function isLauncherWindow(event) {
    return window && !window.isDestroyed() &&
        event.sender === window.webContents && event.senderFrame === window.webContents.mainFrame;
}

if (app.requestSingleInstanceLock()) {
    ipcMain.on('launcher:close', event => {
        // Don't let the user close the window mid-injection and orphan a vanilla game process.
        if (isLauncherWindow(event) && !running) app.quit();
    });
    ipcMain.on('launcher:retry', event => {
        if (isLauncherWindow(event)) void runLauncher();
    });
    // Acciones de la ventana de salas. Cada una devuelve {ok, result | error}.
    const lobbyActions = {
        list: () => lobby.listRooms(),
        create: options => lobby.createRoom({
            name: String(options?.name || '').slice(0, 24),
            maxPlayers: Number(options?.maxPlayers) || 4,
            isPublic: options?.isPublic !== false
        }),
        join: code => lobby.joinRoom(code),
        leave: () => lobby.leaveRoom(),
        setMaxPlayers: n => lobby.setMaxPlayers(Number(n)),
        setCollision: changes => lobby.setCollision(changes && typeof changes === 'object' ? {
            enabled: changes.enabled, startGrace: changes.startGrace, pipesDoors: changes.pipesDoors
        } : {}),
        kick: peer => lobby.kick(String(peer)),
        abort: () => lobby.abort(),
        setLanguage: lang => lobby.setLanguage(String(lang)),
        // Copia el codigo de la sala actual (solo eso: la ventana no puede escribir otra cosa).
        copyCode: () => {
            const code = lobby.snapshot()?.room?.code;
            if (code) clipboard.writeText(String(code));
            return code || null;
        },
        state: () => lobby.snapshot()
    };
    ipcMain.handle('lobby:action', async (event, action, arg) => {
        if (!isLauncherWindow(event) || !lobby || !Object.hasOwn(lobbyActions, action)) {
            return { ok: false, error: 'No disponible' };
        }
        try {
            return { ok: true, result: await lobbyActions[action](arg) };
        } catch (error) {
            return { ok: false, error: error.message };
        }
    });
    app.on('second-instance', () => {
        if (!window || window.isDestroyed()) return;
        if (window.isMinimized()) window.restore();
        window.focus();
    });
    app.once('window-all-closed', () => app.quit());
    app.on('before-quit', () => lobby?.close());
    app.whenReady().then(openWindow).catch(error => {
        console.error(error);
        app.exit(1);
    });
} else {
    app.quit();
}
