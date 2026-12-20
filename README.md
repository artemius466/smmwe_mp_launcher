# SMM:WE Multiplayer Launcher

Put **SMMWE Multiplayer Launcher.exe** next to **SMM_WE.exe** and open the launcher. The first launch of each build extracts Electron into a per-user cache. Later launches reuse that runtime.

Keep the game and launcher together in a folder you can write to without administrator rights, such as a folder under Documents or Desktop. The launcher checks this when you click **Launch**.

Choose **Main** or **Early Access** and click **Launch**. Main uses the GitHub release marked **Latest**. Early Access uses the first published **Pre-release** in the GitHub releases list. The launcher defaults to Main and remembers the channel you last launched with.

Both channels download and verify `release.zip` when the selected release needs to be installed. The launcher then starts the game and closes. If GitHub is unreachable, the launcher can start the game with a verified installation from the selected channel.

The launcher installs the three DLLs shipped in the release ZIP next to the game. After `SMM_WE.exe` opens its window, the launcher uses `memoryjs` to load `mod_entrypoint.dll` into the game process it started.

## Build on Windows

Use x64 Node.js 22.12 or later, Python, and Visual Studio with Desktop development with C++. From the launcher source directory, skip the upstream `memoryjs` install script and let Electron Builder compile the add-on for the portable build.

```powershell
npm ci --ignore-scripts
npm run dist
```

The portable x64 executable is written to `dist/SMMWE Multiplayer Launcher.exe`. To run the launcher from source without building the portable executable first, run `npx electron-builder install-app-deps --arch=x64` after installing dependencies. Then use `npm start -- "C:\path\to\game"`. Without a path, the development build looks for an `SMM_WE_3_5_1` folder in the launcher directory. The launcher and executable icon use `logo.png`.
