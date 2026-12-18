# mp_collision: colisión entre jugadores

Plugin de Aurie/YYToolkit para el multijugador de SMM:WE. No modifica `mod_entrypoint.dll`: se carga aparte y, después del evento Step de `obj_mario`, resuelve la colisión de tu personaje (Mario, Luigi, Toad o Toadette) contra los jugadores remotos que crea el mod (instancias con la variable `net_peer_id`).

- Pararse encima de otro jugador, saltar desde ahí y dejarse llevar cuando camina (o rebotar, con `BounceSpeed`).
- Chocar con la cabeza desde abajo.
- Empuje lateral: si te empujan, te desplazas hasta chocar con una pared o caer, sin que te atraviesen aunque vengan corriendo. Si empujas tú, avanzas más lento; el otro solo se mueve si su juego también tiene el plugin.

La colisión se calcula en cada cliente: tu juego solo mueve a tu personaje. Para que funcione en ambos sentidos, todos los jugadores deben tener el plugin.

## Compilar e instalar

Requiere Visual Studio con "Desarrollo para el escritorio con C++" y Git.

```powershell
cd collision-plugin
powershell -ExecutionPolicy Bypass -File .\build.ps1 -GameDir "C:\Proyectos\SMM_WE_3_5_1"
```

El script descarga Aurie v2.0.2 y YYToolkit v5.0.0c en `deps\`, compila las tres DLL en `bin\` y las copia al juego:

```
SMM_WE_3_5_1\mods\AurieCore.dll
SMM_WE_3_5_1\mods\aurie\YYToolkit.dll
SMM_WE_3_5_1\mods\aurie\mp_collision.dll
```

El launcher inyecta `mods\AurieCore.dll` justo después de `mod_entrypoint.dll` si el archivo existe; sin él, el launcher funciona igual que antes.

## Configuración

`mp_collision.cfg` se crea junto a `SMM_WE.exe` la primera vez:

| Clave | Por defecto | Efecto |
|---|---|---|
| `Enabled` | 1 | Activa o desactiva el plugin |
| `StandOnHead` | 1 | Poder pararse encima de otro jugador |
| `HeadBump` | 1 | Chocar con la cabeza desde abajo |
| `SidePush` | 1 | Bloqueo lateral |
| `BounceSpeed` | 0 | Mayor que 0: rebote al caer encima (prueba 4) |
| `CarryOnHead` | 1 | El jugador de abajo te lleva cuando camina |
| `PushOverlap` | 6 | Píxeles que el que empuja puede meterse en el otro |
| `PushSpeedFactor` | 0.9 | Velocidad al empujar (1 = sin frenar) |
| `UseMaskSprites` | 1 | Usa `spr_smallmask`/`spr_bigmask` como caja del jugador remoto |
| `Debug` | 0 | Escribe las cajas detectadas en el log |
| `ConsoleMode` | hidden | Ventana YYToolkit Log: `hidden` (no se abre), `corner` (pequeña en la esquina) o `normal`. Las claves que falten en un `mp_collision.cfg` antiguo se añaden solas |
| `Diagnostic` | 0 | 1 = escribe `mp_diag.log` (Ctrl+Shift+D vuelca la sala) |
| `ExtraObject` | vacío | Nombre del objeto remoto si la detección automática falla |
| `PipeRange` | 48 | Salas con "sin colisión cerca de tuberías y puertas": distancia en píxeles (16 = 1 cuadro, 48 = 3 cuadros) |
| `PipeObjects` | vacío | Objetos extra que cuentan como tubería o puerta, separados por coma |
| `PipeIgnore` | vacío | Objetos detectados por nombre que no cuentan, separados por coma |

## Colisión en las salas

Dentro de una sala, el anfitrión elige la colisión en la ventana de salas (solo se puede cambiar mientras la sala está esperando nivel; durante la partida queda bloqueada):

- **Colisión entre jugadores**: activada o desactivada para toda la partida.
- **Sin colisión los primeros 5 s después de ¡YA!**: al salir todos de la misma casilla, el juego muestra abajo a la izquierda "Colisión en 5, 4, 3, 2, 1" y luego "¡Colisión activada!".
- **Sin colisión cerca de tuberías y puertas**: si uno de los dos jugadores está a `PipeRange` píxeles o menos de una tubería en la que se puede entrar o de una puerta visible, no chocan entre sí. Las tuberías de decoración (en el nivel, `wrp=0`) no cuentan. Se detectan por el nombre del objeto (`pipe`, `tubo`, `tuber`, `door`, `puerta`, `warp`); en cada nivel `mp_collision.log` escribe cuáles encontró, qué variable usa para saber si se puede entrar y todos los objetos del nivel, para ajustar `PipeObjects`/`PipeIgnore` si hace falta.

Cuando la colisión vuelve (pasados los 5 s, al alejarse de una tubería o cuando otro jugador reaparece) y dos jugadores ya están uno dentro del otro, no se empujan de golpe: se atraviesan hasta separarse.

Fuera de una sala manda `Enabled` de `mp_collision.cfg`. Con `Enabled=0` no hay colisión aunque la sala la tenga activada.

El registro se escribe en `mp_collision.log`, junto al juego.
