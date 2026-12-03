const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const { Arch, build, Platform } = require('electron-builder');
const nsis = require('app-builder-lib/out/targets/nsis/nsisUtil');

async function buildPortable() {
    const originalTemplates = nsis.nsisTemplatesDir;
    const templates = await fs.mkdtemp(path.join(os.tmpdir(), 'smmwe-launcher-nsis-'));
    try {
        // Use the portable bootstrap without changing electron-builder's installed templates.
        await fs.cp(originalTemplates, templates, { recursive: true });
        await fs.copyFile(path.join(__dirname, 'portable.nsi'), path.join(templates, 'portable.nsi'));
        nsis.nsisTemplatesDir = templates;

        const electronDist = process.env.SMMWE_ELECTRON_DIST;
        await build({
            targets: Platform.WINDOWS.createTarget(['portable'], Arch.x64),
            config: electronDist ? { electronDist: path.resolve(electronDist) } : {}
        });
    } finally {
        nsis.nsisTemplatesDir = originalTemplates;
        await fs.rm(templates, { recursive: true, force: true });
    }
}

buildPortable().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
