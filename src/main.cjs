const { app, BrowserWindow, ipcMain, Menu } = require('electron');
const { unlink } = require('node:fs/promises');
const path = require('node:path');
const { spawn, execFile } = require('node:child_process');

const gameDir = app.isPackaged
    ? process.env.PORTABLE_EXECUTABLE_DIR || path.dirname(process.execPath)
    : path.resolve(process.argv[2] || path.join(__dirname, '../SMM_WE_3_5_1'));

let window;
let running = false;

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
        const game = spawn(gameExe, [], { cwd: gameDir, detached: true, stdio: 'ignore' });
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

        gamePid = await startGame(gameExe);

        report({ title: 'Injecting multiplayer mod', detail: 'Waiting for the game to initialize' });
        await waitUntilInjectable(gamePid);

        report({ title: 'Injecting multiplayer mod', detail: 'Loading mod_entrypoint.dll' });
        const dllPath = path.join(gameDir, 'mod_entrypoint.dll');
        const { handle } = memoryjs.openProcess(gamePid);
        try {
            if (!memoryjs.injectDll(handle, dllPath)) {
                throw new Error('Couldn’t load mod_entrypoint.dll into the game.');
            }
        } finally {
            memoryjs.closeProcess(handle);
        }

        report({
            title: 'Multiplayer ready',
            detail: `Mod loaded into PID ${gamePid}`,
            progress: 100
        });

        app.quit();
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
    app.on('second-instance', () => {
        if (!window || window.isDestroyed()) return;
        if (window.isMinimized()) window.restore();
        window.focus();
    });
    app.once('window-all-closed', () => app.quit());
    app.whenReady().then(openWindow).catch(error => {
        console.error(error);
        app.exit(1);
    });
} else {
    app.quit();
}
