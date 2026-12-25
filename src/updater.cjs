const { constants, createReadStream, createWriteStream } = require('node:fs');
const fs = require('node:fs/promises');
const path = require('node:path');
const { createHash, randomUUID } = require('node:crypto');
const { Readable, Transform } = require('node:stream');
const { pipeline } = require('node:stream/promises');
const { setTimeout: delay } = require('node:timers/promises');
const semver = require('semver');
const yauzl = require('yauzl');

const REPO = 'artemius466/smmwe-mp-releases';
const RELEASE_API = `https://api.github.com/repos/${REPO}/releases`;
const CHECK_ATTEMPTS = 3;
const CHECK_TIMEOUT_MS = 30_000;
const DOWNLOAD_HOSTS = new Set(['github.com', 'release-assets.githubusercontent.com', 'objects.githubusercontent.com']);
const MOD_FILES = ['EOSSDK-Win64-Shipping.dll', 'mod_entrypoint.dll', 'YYTKStandalone.dll'];
const RECEIPT = '.smmwe-mp-version.json';
const MANAGED_FILES = [...MOD_FILES, RECEIPT];
const UPDATE_DIR = '.smmwe-mp-update';
const SIZE_LIMIT = 256 * 1024 * 1024;
const SHA256 = /^[\da-f]{64}$/i;

async function statIfPresent(filePath) {
    try {
        return await fs.lstat(filePath);
    } catch (error) {
        if (error.code !== 'ENOENT') throw error;
        return null;
    }
}

async function isRegularFile(filePath) {
    return (await statIfPresent(filePath))?.isFile() === true;
}

async function checkFolderWritable(gameDir) {
    const probePath = path.join(gameDir, `.smmwe-write-test-${randomUUID()}.tmp`);
    try {
        const probe = await fs.open(probePath, 'wx');
        try {
            await probe.close();
        } finally {
            await fs.unlink(probePath);
        }
    } catch (error) {
        if (!['EACCES', 'EPERM', 'EROFS'].includes(error.code)) throw error;
        throw new Error('Can’t write to this folder. Move the game and launcher together to a writable folder like Documents or Desktop.', { cause: error });
    }
}

async function hashFile(filePath) {
    const hash = createHash('sha256');
    for await (const chunk of createReadStream(filePath)) hash.update(chunk);
    return hash.digest('hex');
}

async function readInstalledRelease(gameDir) {
    const receiptPath = path.join(gameDir, RECEIPT);
    if (!(await isRegularFile(receiptPath))) return null;

    let receipt;
    try {
        receipt = JSON.parse(await fs.readFile(receiptPath, 'utf8'));
    } catch (error) {
        if (error instanceof SyntaxError) return null;
        throw error;
    }
    if (!receipt || typeof receipt.version !== 'string' || !semver.valid(receipt.version)) return null;

    for (const name of MOD_FILES) {
        const digest = receipt.files?.[name];
        const filePath = path.join(gameDir, name);
        if (typeof digest !== 'string' || !SHA256.test(digest) || !(await isRegularFile(filePath))) return null;
        if (await hashFile(filePath) !== digest) return null;
    }
    return { version: receipt.version, tag: receipt.tag, channel: receipt.channel ?? 'main' };
}

async function fetchReleases(url, signal) {
    const response = await fetch(url, {
        headers: { Accept: 'application/vnd.github+json', 'User-Agent': 'SMMWE-MP-Launcher' },
        redirect: 'error',
        signal
    });
    if (!response.ok) {
        await response.body?.cancel();
        const error = new Error(`GitHub returned HTTP ${response.status}.`);
        error.status = response.status;
        throw error;
    }
    return response;
}

async function latestPrerelease(signal) {
    for (let page = 1; ; page++) {
        const response = await fetchReleases(`${RELEASE_API}?per_page=100&page=${page}`, signal);
        const releases = await response.json();
        if (!Array.isArray(releases)) throw new Error('GitHub returned an invalid release list.');

        const release = releases.find(entry => entry?.prerelease === true && entry.draft === false);
        if (release) return release;
        if (!/\brel="next"/.test(response.headers.get('link') ?? '')) return null;
    }
}

async function releaseForChannel(channel) {
    const signal = AbortSignal.timeout(CHECK_TIMEOUT_MS);
    const release = channel === 'early-access'
        ? await latestPrerelease(signal)
        : await (await fetchReleases(`${RELEASE_API}/latest`, signal)).json();
    if (!release) return null;
    const tag = release?.tag_name;
    const version = typeof tag === 'string' ? semver.valid(tag) : null;
    if (!version) throw new Error('GitHub returned an invalid release version.');

    return { channel, tag, version, asset: release.assets?.find(asset => asset.name === 'release.zip') };
}

async function checkForUpdates(channel, report) {
    for (let attempt = 1; ; attempt++) {
        try {
            return await releaseForChannel(channel);
        } catch (error) {
            const timedOut = error.name === 'TimeoutError';
            const retryable = timedOut || error instanceof TypeError ||
                error.status === 408 || error.status >= 500;
            if (!retryable || attempt >= CHECK_ATTEMPTS) {
                const reason = timedOut ? 'GitHub timed out.' :
                    error instanceof TypeError ? 'Could not reach GitHub.' : error.message;
                throw new Error(`Could not check for updates. ${reason} Try again later.`, { cause: error });
            }
            report({ title: 'Checking for updates', detail: `Retrying GitHub (attempt ${attempt + 1} of ${CHECK_ATTEMPTS})` });
            await delay(1000 * attempt);
        }
    }
}

async function fetchArchive(tag) {
    let url = new URL(`https://github.com/${REPO}/releases/download/${encodeURIComponent(tag)}/release.zip`);
    const signal = AbortSignal.timeout(180_000);
    for (let attempt = 0; attempt < 5; attempt++) {
        if (url.protocol !== 'https:' || !DOWNLOAD_HOSTS.has(url.hostname) || url.port || url.username || url.password) {
            throw new Error('GitHub redirected the download to an unexpected address.');
        }

        const response = await fetch(url, { redirect: 'manual', signal });
        if (response.ok && response.body) return response.body;

        const location = response.headers.get('location');
        await response.body?.cancel();
        if (response.status < 300 || response.status >= 400 || !location) {
            throw new Error(`GitHub download returned HTTP ${response.status}.`);
        }
        url = new URL(location, url);
    }
    throw new Error('GitHub sent too many download redirects.');
}

async function downloadArchive(release, archivePath, report) {
    const asset = release.asset;
    const size = asset?.size;
    const digest = typeof asset?.digest === 'string' && /^sha256:([\da-f]{64})$/i.exec(asset.digest);
    if (!Number.isSafeInteger(size) || size <= 0 || size > SIZE_LIMIT || !digest) {
        throw new Error('GitHub did not publish a verifiable release.zip for this version.');
    }

    const body = await fetchArchive(release.tag);
    const hash = createHash('sha256');
    let downloaded = 0;
    let lastPercent = -1;
    const monitor = new Transform({
        transform(chunk, _encoding, callback) {
            downloaded += chunk.length;
            if (downloaded > size) return callback(new Error('The download exceeded the published size.'));

            hash.update(chunk);
            const percent = Math.floor(downloaded * 100 / size);
            if (percent !== lastPercent) {
                lastPercent = percent;
                report({ title: `Downloading ${release.version}`, detail: `${percent}% downloaded`, progress: percent });
            }
            callback(null, chunk);
        }
    });

    await pipeline(Readable.fromWeb(body), monitor, createWriteStream(archivePath, { flags: 'wx' }));
    if (downloaded !== size || hash.digest('hex') !== digest[1].toLowerCase()) {
        throw new Error('The download did not match the SHA-256 checksum published by GitHub.');
    }
}

async function unpackArchive(archivePath, stagingDir) {
    const zip = await yauzl.openPromise(archivePath, { strictFileNames: true });
    const pending = new Set(MOD_FILES);
    let totalSize = 0;
    try {
        for await (const entry of zip.eachEntry()) {
            const name = entry.fileName;
            totalSize += entry.uncompressedSize;
            if (!pending.delete(name) || !entry.uncompressedSize || totalSize > SIZE_LIMIT) {
                throw new Error('The ZIP contains unexpected files or file sizes.');
            }
            await pipeline(
                await zip.openReadStreamPromise(entry),
                createWriteStream(path.join(stagingDir, name), { flags: 'wx' })
            );
        }
        if (pending.size) throw new Error('The ZIP is missing required multiplayer files.');
    } finally {
        zip.close();
    }
}

async function recoverUpdate(gameDir) {
    const stagingDir = path.join(gameDir, UPDATE_DIR);
    const existing = await statIfPresent(stagingDir);
    if (!existing) return;
    if (!existing.isDirectory()) throw new Error(`${UPDATE_DIR} must be a regular directory.`);

    const ready = path.join(stagingDir, 'ready');
    if (await isRegularFile(ready)) {
        for (const name of MANAGED_FILES) {
            if (await isRegularFile(path.join(stagingDir, name))) continue;
            const backup = path.join(stagingDir, `backup-${name}`);
            const target = path.join(gameDir, name);
            if (await isRegularFile(backup)) {
                const temporary = path.join(stagingDir, `restore-${name}`);
                await fs.rm(temporary, { force: true });
                await fs.copyFile(backup, temporary, constants.COPYFILE_EXCL);
                await fs.rename(temporary, target);
            } else {
                await fs.rm(target, { force: true });
            }
        }
        await fs.unlink(ready);
    }
    await fs.rm(stagingDir, { recursive: true, force: true });
}

async function installRelease(gameDir, release, report) {
    const stagingDir = path.join(gameDir, UPDATE_DIR);
    const archivePath = path.join(stagingDir, 'release.zip');
    const ready = path.join(stagingDir, 'ready');
    await fs.mkdir(stagingDir);

    try {
        report({ title: `Downloading ${release.version}`, detail: 'Getting release.zip from GitHub', progress: 0 });
        await downloadArchive(release, archivePath, report);
        report({ title: `Installing ${release.version}`, detail: 'Updating multiplayer files' });
        await unpackArchive(archivePath, stagingDir);

        const files = {};
        for (const name of MOD_FILES) files[name] = await hashFile(path.join(stagingDir, name));
        const { version, tag, channel } = release;
        const receipt = JSON.stringify({ version, tag, channel, files }, null, 2);
        await fs.writeFile(path.join(stagingDir, RECEIPT), receipt + '\n', { flag: 'wx' });

        for (const name of MANAGED_FILES) {
            const current = path.join(gameDir, name);
            const entry = await statIfPresent(current);
            if (!entry) continue;
            if (!entry.isFile()) throw new Error(`${name} must be a regular file.`);
            await fs.copyFile(current, path.join(stagingDir, `backup-${name}`), constants.COPYFILE_EXCL);
        }

        // The ready marker means all backups exist and replacements may have begun.
        await fs.writeFile(ready, '', { flag: 'wx' });
        for (const name of MANAGED_FILES) {
            await fs.rename(path.join(stagingDir, name), path.join(gameDir, name));
        }
        await fs.unlink(ready);
    } finally {
        await recoverUpdate(gameDir);
    }
}

async function prepareGame(gameDir, report, channel = 'main') {
    const gameExe = path.join(gameDir, 'SMM_WE.exe');
    if (!(await isRegularFile(gameExe))) {
        throw new Error('Place this launcher in the same folder as SMM_WE.exe, then open it again.');
    }
    await checkFolderWritable(gameDir);

    const channelName = channel === 'early-access' ? 'Early Access' : 'Main';
    report({ title: 'Checking for updates', detail: `Looking up the latest ${channelName} release` });
    await recoverUpdate(gameDir);
    const release = await checkForUpdates(channel, report);
    if (!release) throw new Error(`There is no published ${channelName} release on GitHub yet.`);

    const installed = await readInstalledRelease(gameDir);
    if (installed?.channel !== channel || installed.version !== release.version ||
        (installed.tag && installed.tag !== release.tag)) {
        await installRelease(gameDir, release, report);
    }
    return { gameExe, version: release.version };
}

module.exports = { prepareGame };
