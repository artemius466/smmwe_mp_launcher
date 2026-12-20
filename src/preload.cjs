const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('launcher', {
    onStatus: callback => {
        ipcRenderer.on('launcher:status', (_event, state) => callback(state));
    },
    close: () => ipcRenderer.send('launcher:close'),
    launch: channel => ipcRenderer.send('launcher:launch', channel)
});
