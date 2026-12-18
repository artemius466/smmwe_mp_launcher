# Servidor de salas (Cloudflare Workers)

Maneja salas con anfitrión, número máximo de jugadores, elección de nivel, arranque sincronizado y ganador. Las posiciones de los personajes no pasan por aquí: las sigue sincronizando el mod.

Dirección una vez publicado: `https://salas.smmwe-salas.workers.dev`

## Arranque sincronizado

1. El anfitrión elige el nivel y pulsa Jugar: todos, **también el anfitrión**, reciben `prepare`.
2. Cada juego carga el nivel y se queda **congelado**; al estar listo envía `ready`.
3. Cuando todos están listos (o pasan 25 s; quien no cargó queda fuera de esa partida), el servidor envía `go` con una hora de salida = ahora + 3,5 s.
4. Cada cliente sincroniza su reloj con el servidor (ping/pong) y descongela exactamente a esa hora, con cuenta atrás.
5. El primer `finish` válido gana; el servidor ignora metas anteriores a la salida. Todos reciben `winner`, ven el nombre y a los 6 s vuelven a la sala.

## Publicar

```powershell
cd C:\Proyectos\smmwe_mp_launcher\lobby-server
npm install
npx wrangler login      # abre el navegador: autorizas tú, no se comparte ninguna clave
npm run deploy
```

Comprobar: abrir `https://salas.smmwe-salas.workers.dev/health` debe mostrar `ok`.

## Probar en local

```powershell
npx wrangler dev        # terminal 1
npm test                # terminal 2 (simula 3 jugadores)
npm test -- https://salas.smmwe-salas.workers.dev   # contra el servidor publicado
```
