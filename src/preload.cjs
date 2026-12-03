const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('launcher', {
    onStatus: callback => {
        ipcRenderer.on('launcher:status', (_event, state) => callback(state));
    },
    painted: () => ipcRenderer.send('launcher:painted'),
    close: () => ipcRenderer.send('launcher:close'),
    retry: () => ipcRenderer.send('launcher:retry')
});
