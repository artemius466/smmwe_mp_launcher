// mp_collision - Colision entre jugadores para el mod multijugador de SMM:WE.
//
// Modulo de Aurie / YYToolkit independiente: no modifica mod_entrypoint.dll.
// Despues del evento Step de obj_mario (donde el juego calcula la fisica y
// todavia no ha movido a Mario con hspeed/vspeed), compara la caja de colision
// de tu Mario con la de cada jugador remoto creado por el mod (instancias con
// la variable "net_peer_id") y corrige posicion y velocidad igual que el juego
// hace con los bloques solidos: aterrizar encima, chocar con la cabeza y
// empujar a los lados.
//
// Configuracion: mp_collision.cfg junto a SMM_WE.exe (se crea si no existe).

#include <YYToolkit/YYTK_Shared.hpp>
#include "Bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace Aurie;
using namespace YYTK;

namespace
{
	// Firma real del hook de ExecuteIt en YYTK Next (ver Hooks.cpp: HkExecuteIt).
	using CodeEvent = FunctionWrapper<bool(CInstance*, CInstance*, CCode*, RValue*, int)>;

	constexpr double ALL_INSTANCES = -3.0; // "all" en GML

	YYTKInterface* g_Yytk = nullptr;
	fs::path g_GameDir;

	struct Config
	{
		bool Enabled = true;
		bool StandOnHead = true;   // poder pararse encima de otro jugador
		bool HeadBump = true;      // chocar con la cabeza desde abajo
		bool SidePush = true;      // bloquear lateralmente
		double BounceSpeed = 0.0;  // >0: rebota al caer encima (p. ej. 4)
		bool CarryOnHead = true;   // el de abajo te lleva al caminar
		double PushOverlap = 6.0;  // pixeles que el que empuja puede meterse en el otro
		double PushSpeedFactor = 0.9; // velocidad del que empuja (0.9 = 90 %)
		bool UseMaskSprites = true;// usar spr_smallmask/spr_bigmask como caja remota
		bool Debug = false;        // informacion extra en consola y log
		bool Diagnostic = false;   // mp_diag.log para analizar el juego (salas, niveles, meta)
		int BridgePort = 47391;    // conexion local con el launcher
		std::string ConsoleMode = "hidden"; // ventana "YYToolkit Log": hidden, corner (pequena, esquina) o normal
		std::string ExtraObject;   // nombre de objeto remoto forzado (opcional)
		double PipeDistance = 48.0; // distancia (px) a tuberias/puertas en la que no hay colision (48 = 3 cuadros)
		std::string PipeObjects;   // objetos extra que cuentan como tuberia/puerta, separados por coma
		std::string PipeIgnore;    // objetos detectados por nombre que NO cuentan, separados por coma
	} g_Cfg;

	// Reglas de colision de la sala (el launcher las manda en "mode"; el anfitrion las elige
	// en la ventana de salas). Fuera de una sala manda mp_collision.cfg.
	struct RoomCollision
	{
		bool InRoom = false;
		bool On = true;              // colision entre jugadores
		bool StartGrace = true;      // sin colision los primeros 5 s despues de "YA!"
		bool PipesDoors = true;      // sin colision cerca de tuberias y puertas
		ULONGLONG ActiveAt = 0;      // hora en la que vuelve la colision tras "YA!" (0 = sin espera)
		ULONGLONG AnnouncedUntil = 0;// "Colision activada" en pantalla hasta esta hora
		bool LoggedOn = false;       // "Colision activada" ya escrito en el registro
	} g_RoomCol;
	constexpr ULONGLONG START_GRACE_MS = 5000;

	struct Box
	{
		double l = 0, t = 0, r = 0, b = 0;
		bool Valid() const { return r - l >= 2 && b - t >= 2; }
	};

	struct MaskInfo
	{
		bool ok = false;
		double l = 0, t = 0, r = 0, b = 0; // bbox relativa al origen del sprite
	};

	// Estado cacheado
	double g_ObjSolid = -1;
	MaskInfo g_SmallMask, g_BigMask;
	bool g_AssetsResolved = false;
	std::set<int64_t> g_RemoteObjects;   // object_index de los actores remotos
	uint64_t g_FrameCounter = 0;
	std::string g_MyPeerId;
	std::ofstream g_Log;

	// ---------------------------------------------------------------- utilidades

	void Log(const char* fmt, ...)
	{
		char buffer[1024];
		va_list args;
		va_start(args, fmt);
		vsnprintf(buffer, sizeof(buffer), fmt, args);
		va_end(args);

		if (g_Yytk)
			g_Yytk->Print(CM_LIGHTAQUA, "[mp_collision] %s", buffer);
		if (g_Log.is_open())
		{
			SYSTEMTIME st;
			GetLocalTime(&st);
			char stamp[32];
			snprintf(stamp, sizeof(stamp), "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
			g_Log << stamp << buffer << '\n';
			g_Log.flush();
		}
	}

	std::string Trim(std::string s)
	{
		auto not_space = [](unsigned char c) { return !std::isspace(c); };
		s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
		s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
		return s;
	}

	bool ParseBool(const std::string& v) { return v == "1" || v == "true" || v == "on" || v == "si"; }

	void LoadConfig()
	{
		const fs::path cfg_path = g_GameDir / "mp_collision.cfg";
		if (!fs::exists(cfg_path))
		{
			std::ofstream out(cfg_path);
			out << "; Colision entre jugadores (mp_collision)\n"
				"Enabled=1\n"
				"StandOnHead=1\n"
				"HeadBump=1\n"
				"SidePush=1\n"
				"; Velocidad de rebote al caer encima de otro jugador (0 = quedarse de pie)\n"
				"BounceSpeed=0\n"
				"; El de abajo te lleva cuando camina\n"
				"CarryOnHead=1\n"
				"; Pixeles que el que empuja puede meterse en el otro jugador\n"
				"PushOverlap=6\n"
				"; Velocidad al empujar (1 = sin frenar)\n"
				"PushSpeedFactor=0.9\n"
				"UseMaskSprites=1\n"
				"Debug=0\n"
				"; 1 = escribe mp_diag.log (eventos, variables, F9 para volcar la sala)\n"
				"Diagnostic=0\n"
				"; Ventana YYToolkit Log: hidden (sin ventana), corner (pequena en una esquina) o normal\n"
				"ConsoleMode=hidden\n"
				"; Nombre del objeto de los jugadores remotos si la deteccion automatica falla\n"
				"ExtraObject=\n"
				"; Salas con \"sin colision cerca de tuberias y puertas\": distancia en pixeles (16 = 1 cuadro)\n"
				"PipeRange=48\n"
				"; Objetos extra que cuentan como tuberia o puerta (separados por coma)\n"
				"PipeObjects=\n"
				"; Objetos detectados por nombre que no cuentan (separados por coma)\n"
				"PipeIgnore=\n";
		}

		std::ifstream in(cfg_path);
		std::string line;
		while (std::getline(in, line))
		{
			line = Trim(line);
			if (line.empty() || line[0] == ';' || line[0] == '#')
				continue;
			auto eq = line.find('=');
			if (eq == std::string::npos)
				continue;
			std::string key = Trim(line.substr(0, eq));
			std::string val = Trim(line.substr(eq + 1));

			if (key == "Enabled") g_Cfg.Enabled = ParseBool(val);
			else if (key == "StandOnHead") g_Cfg.StandOnHead = ParseBool(val);
			else if (key == "HeadBump") g_Cfg.HeadBump = ParseBool(val);
			else if (key == "SidePush") g_Cfg.SidePush = ParseBool(val);
			else if (key == "BounceSpeed") g_Cfg.BounceSpeed = std::atof(val.c_str());
			else if (key == "CarryOnHead") g_Cfg.CarryOnHead = ParseBool(val);
			else if (key == "PushOverlap") g_Cfg.PushOverlap = std::atof(val.c_str());
			else if (key == "PushSpeedFactor") g_Cfg.PushSpeedFactor = std::atof(val.c_str());
			else if (key == "UseMaskSprites") g_Cfg.UseMaskSprites = ParseBool(val);
			else if (key == "Debug") g_Cfg.Debug = ParseBool(val);
			else if (key == "ExtraObject") g_Cfg.ExtraObject = val;
			else if (key == "Diagnostic") g_Cfg.Diagnostic = ParseBool(val);
			else if (key == "BridgePort") g_Cfg.BridgePort = std::atoi(val.c_str());
			else if (key == "ShowConsole") g_Cfg.ConsoleMode = ParseBool(val) ? "normal" : "hidden";
			else if (key == "ConsoleMode") g_Cfg.ConsoleMode = val;
			else if (key == "PipeRange") g_Cfg.PipeDistance = (std::max)(0.0, std::atof(val.c_str()));
			// PipeMargin / PipeDistance: nombres de versiones de prueba anteriores, se ignoran.
			else if (key == "PipeObjects") g_Cfg.PipeObjects = val;
			else if (key == "PipeIgnore") g_Cfg.PipeIgnore = val;
		}

		// Claves nuevas que no estan en un mp_collision.cfg antiguo: se anaden con su valor
		// por defecto, asi nadie tiene que editar el archivo a mano.
		{
			std::ifstream again(cfg_path);
			std::stringstream existing;
			existing << again.rdbuf();
			const std::string text = existing.str();
			static const std::pair<const char*, const char*> DEFAULTS[] = {
				{ "CarryOnHead", "; El de abajo te lleva cuando camina\nCarryOnHead=1" },
				{ "PushOverlap", "; Pixeles que el que empuja puede meterse en el otro jugador\nPushOverlap=6" },
				{ "PushSpeedFactor", "; Velocidad al empujar (1 = sin frenar)\nPushSpeedFactor=0.9" },
				{ "Diagnostic", "; 1 = escribe mp_diag.log (eventos, variables, Ctrl+Shift+D para volcar la sala)\nDiagnostic=0" },
				{ "ConsoleMode", "; Ventana YYToolkit Log: hidden (sin ventana), corner (pequena en una esquina) o normal\nConsoleMode=hidden" },
				{ "PipeRange", "; Salas con \"sin colision cerca de tuberias y puertas\": distancia en pixeles (16 = 1 cuadro)\nPipeRange=48" },
				{ "PipeObjects", "; Objetos extra que cuentan como tuberia o puerta (separados por coma)\nPipeObjects=" },
				{ "PipeIgnore", "; Objetos detectados por nombre que no cuentan (separados por coma)\nPipeIgnore=" },
			};
			std::string missing;
			for (auto& [key, block] : DEFAULTS)
			{
				const std::string k = std::string(key) + "=";
				if (text.find("\n" + k) == std::string::npos && text.rfind(k, 0) != 0)
					missing += std::string(block) + "\n";
			}
			if (!missing.empty())
			{
				in.close();
				std::ofstream append(cfg_path, std::ios::app | std::ios::binary);
				if (!text.empty() && text.back() != '\n')
					append << "\n";
				append << missing;
			}
		}

		// Peer ID propio, para no chocar con nuestro propio actor si el mod lo crea.
		std::ifstream mp(g_GameDir / "multiplayer_settings.cfg");
		while (std::getline(mp, line))
		{
			if (line.rfind("MyPeerID=", 0) == 0)
				g_MyPeerId = Trim(line.substr(9));
		}
	}

	RValue Call(const char* name, std::vector<RValue> args)
	{
		return g_Yytk->CallBuiltin(name, std::move(args));
	}

	RValue CallSelf(CInstance* self, const char* name, std::vector<RValue> args)
	{
		RValue result;
		g_Yytk->CallBuiltinEx(result, name, self, self, std::move(args));
		return result;
	}

	double GetB(CInstance* inst, const char* name)
	{
		RValue v;
		if (!AurieSuccess(g_Yytk->GetBuiltin(name, inst, NULL_INDEX, v)))
			return 0.0;
		return v.ToDouble();
	}

	void SetB(CInstance* inst, const char* name, double value)
	{
		RValue v(value);
		g_Yytk->SetBuiltin(name, inst, NULL_INDEX, v);
	}

	// Variable de instancia (no built-in). Devuelve nullopt si no existe.
	std::optional<double> GetVar(CInstance* inst, const char* name)
	{
		RValue* member = nullptr;
		if (!AurieSuccess(g_Yytk->GetInstanceMember(inst->ToRValue(), name, member)) || !member)
			return std::nullopt;
		if (member->m_Kind == VALUE_UNDEFINED || member->m_Kind == VALUE_UNSET)
			return std::nullopt;
		return member->ToDouble();
	}

	void SetVar(CInstance* inst, const char* name, double value)
	{
		RValue* member = nullptr;
		if (AurieSuccess(g_Yytk->GetInstanceMember(inst->ToRValue(), name, member)) && member)
			*member = RValue(value);
	}

	// Para instancias remotas trabajamos con su id (sin punteros).
	double RemoteGet(const RValue& id, const char* name)
	{
		return Call("variable_instance_get", { id, RValue(name) }).ToDouble();
	}

	bool RemoteHas(const RValue& id, const char* name)
	{
		return Call("variable_instance_exists", { id, RValue(name) }).ToBoolean();
	}

	double AssetIndex(const char* name)
	{
		return Call("asset_get_index", { RValue(name) }).ToDouble();
	}

	MaskInfo ReadMask(const char* sprite_name)
	{
		MaskInfo m;
		double spr = AssetIndex(sprite_name);
		if (spr < 0)
			return m;
		RValue s(spr);
		double xo = Call("sprite_get_xoffset", { s }).ToDouble();
		double yo = Call("sprite_get_yoffset", { s }).ToDouble();
		m.l = Call("sprite_get_bbox_left", { s }).ToDouble() - xo;
		m.r = Call("sprite_get_bbox_right", { s }).ToDouble() - xo;
		m.t = Call("sprite_get_bbox_top", { s }).ToDouble() - yo;
		m.b = Call("sprite_get_bbox_bottom", { s }).ToDouble() - yo;
		m.ok = (m.r - m.l) >= 2 && (m.b - m.t) >= 2;
		return m;
	}

	void ResolveAssets()
	{
		if (g_AssetsResolved)
			return;
		g_AssetsResolved = true;

		g_ObjSolid = AssetIndex("obj_solid");
		g_SmallMask = ReadMask("spr_smallmask");
		g_BigMask = ReadMask("spr_bigmask");

		if (!g_Cfg.ExtraObject.empty())
		{
			double obj = AssetIndex(g_Cfg.ExtraObject.c_str());
			if (obj >= 0)
				g_RemoteObjects.insert(static_cast<int64_t>(obj));
		}

		Log("Assets: obj_solid=%.0f smallmask=%s bigmask=%s",
			g_ObjSolid, g_SmallMask.ok ? "ok" : "no", g_BigMask.ok ? "ok" : "no");
	}

	// Busca en toda la sala instancias con net_peer_id para saber que objeto usa el mod.
	void DiscoverRemoteObjects()
	{
		int count = Call("instance_number", { RValue(ALL_INSTANCES) }).ToInt32();
		for (int i = 0; i < count; i++)
		{
			RValue id = Call("instance_find", { RValue(ALL_INSTANCES), RValue(static_cast<double>(i)) });
			if (!RemoteHas(id, "net_peer_id"))
				continue;

			int64_t obj = static_cast<int64_t>(RemoteGet(id, "object_index"));
			if (g_RemoteObjects.insert(obj).second)
			{
				std::string name = Call("object_get_name", { RValue(static_cast<double>(obj)) }).ToString();
				Log("Detectado objeto de jugador remoto: %s (indice %lld)", name.c_str(), obj);
			}
		}
	}

	Box RemoteBox(const RValue& id)
	{
		Box box;
		const double x = RemoteGet(id, "x");
		const double y = RemoteGet(id, "y");

		if (g_Cfg.UseMaskSprites && g_SmallMask.ok && g_BigMask.ok)
		{
			// Elegimos la mascara segun el sprite que muestra el jugador remoto.
			std::string sprite = Call("sprite_get_name", { RValue(RemoteGet(id, "sprite_index")) }).ToString();
			std::transform(sprite.begin(), sprite.end(), sprite.begin(), [](unsigned char c) { return (char)std::tolower(c); });
			const bool is_small = sprite.find("small") != std::string::npos || sprite.find("mini") != std::string::npos;
			const MaskInfo& m = is_small ? g_SmallMask : g_BigMask;

			const double xs = RemoteGet(id, "image_xscale") < 0 ? -1.0 : 1.0;
			const double a = x + m.l * xs, c = x + m.r * xs;
			box.l = (std::min)(a, c);
			box.r = (std::max)(a, c);
			box.t = y + m.t;
			box.b = y + m.b;
			if (box.Valid())
				return box;
		}

		box.l = RemoteGet(id, "bbox_left");
		box.r = RemoteGet(id, "bbox_right");
		box.t = RemoteGet(id, "bbox_top");
		box.b = RemoteGet(id, "bbox_bottom");
		return box;
	}

	bool SolidAt(CInstance* mario, double l, double t, double r, double b)
	{
		if (g_ObjSolid < 0)
			return false;
		RValue hit = CallSelf(mario, "collision_rectangle",
			{ RValue(l), RValue(t), RValue(r), RValue(b), RValue(g_ObjSolid), RValue(true), RValue(true) });
		// collision_rectangle devuelve noone (-4) si no hay nada.
		return hit.ToDouble() >= 0;
	}

	bool IsPaused()
	{
		RValue exists = Call("variable_global_exists", { RValue("pp") });
		if (!exists.ToBoolean())
			return false;
		return Call("variable_global_get", { RValue("pp") }).ToDouble() != 0.0;
	}

	// ------------------------------------------------------------- colision

	// Memoria por jugador remoto: de que lado estamos, para que un empuje rapido
	// no nos haga "atravesarlo" cuando los centros se cruzan.
	struct ContactInfo
	{
		int Side = 0;               // -1: tu personaje esta a la izquierda, +1: a la derecha
		uint64_t LastFrame = 0;
	};
	std::map<int64_t, ContactInfo> g_Contacts;

	// Mueve a Mario hasta dx pixeles en horizontal sin meterlo en un bloque solido.
	// Devuelve cuanto se movio realmente.
	double MoveX(CInstance* mario, const Box& M, double dx)
	{
		if (dx == 0.0)
			return 0.0;
		if (!SolidAt(mario, M.l + dx, M.t + 4, M.r + dx, M.b - 1))
		{
			SetB(mario, "x", GetB(mario, "x") + dx);
			return dx;
		}
		// Hay pared: avanzamos de pixel en pixel hasta tocarla.
		const double step = dx > 0 ? 1.0 : -1.0;
		double moved = 0.0;
		while (std::abs(moved + step) <= std::abs(dx) &&
			!SolidAt(mario, M.l + moved + step, M.t + 4, M.r + moved + step, M.b - 1))
			moved += step;
		if (moved != 0.0)
			SetB(mario, "x", GetB(mario, "x") + moved);
		return moved;
	}

	void ResolveAgainst(CInstance* mario, int64_t remote_id, const Box& R, double remote_dx, double remote_dy)
	{
		Box M{ GetB(mario, "bbox_left"), GetB(mario, "bbox_top"), GetB(mario, "bbox_right"), GetB(mario, "bbox_bottom") };
		if (!M.Valid())
			return;

		double hs = GetB(mario, "hspeed");
		double vs = GetB(mario, "vspeed");
		const double grav = GetB(mario, "gravity");
		const double vs_next = vs + grav; // GM suma la gravedad antes de mover

		const bool overlap_x_next = (M.l + hs) < R.r && (M.r + hs) > R.l;

		// 1) De pie (o cayendo) sobre la cabeza del otro jugador.
		const double tolerance = 5.0 + std::abs(remote_dy);
		if (g_Cfg.StandOnHead && vs_next >= 0 && overlap_x_next &&
			M.b <= R.t + tolerance && (M.b + vs_next) >= R.t - 1)
		{
			const double dy = (R.t - 1) - M.b;
			// La caja se estrecha 2 px por cada lado: si solo estas pegado de costado a una
			// pared o tuberia (cuyas mascaras no siempre encajan al pixel como los bloques),
			// eso no debe impedir que te quedes de pie en su cabeza ni que puedas saltar.
			if (!SolidAt(mario, M.l + 2, M.t + dy, M.r - 2, M.b + dy))
			{
				SetB(mario, "y", GetB(mario, "y") + dy);
				SetB(mario, "gravity", 0.0);

				if (g_Cfg.BounceSpeed > 0 && vs_next > 2.0)
				{
					SetB(mario, "vspeed", -g_Cfg.BounceSpeed);
					return;
				}

				SetB(mario, "vspeed", 0.0);
				// El juego cuenta "statedelay" cuando no hay suelo y a los 4 frames pone
				// state = 2 (en el aire), lo que bloquea el salto (exige state < 2).
				// Lo reiniciamos para que la cabeza del otro cuente como suelo.
				SetVar(mario, "statedelay", 0.0);
				if (auto state = GetVar(mario, "state"); state && *state == 2.0)
					SetVar(mario, "state", std::abs(hs) > 0.1 ? 1.0 : 0.0);
				if (auto jumpnow = GetVar(mario, "jumpnow"); jumpnow && *jumpnow != 0.0)
					CallSelf(mario, "event_user", { RValue(15.0) }); // reinicia salto, spin, etc.

				// Si el de abajo camina, te lleva con el (como una plataforma).
				if (g_Cfg.CarryOnHead && std::abs(remote_dx) > 0.01 && std::abs(remote_dx) < 16.0)
					MoveX(mario, M, remote_dx);
				return;
			}
		}

		// 2) Golpe con la cabeza desde abajo.
		if (g_Cfg.HeadBump && vs < 0 && overlap_x_next &&
			M.t >= R.b - 4 && (M.t + vs) <= R.b + 1)
		{
			const double dy = (R.b + 1) - M.t;
			if (!SolidAt(mario, M.l, M.t + dy, M.r, M.b + dy))
			{
				SetB(mario, "y", GetB(mario, "y") + dy);
				SetB(mario, "vspeed", 0.0);
			}
			return;
		}

		// 3) Choque lateral y empuje.
		if (!g_Cfg.SidePush)
			return;
		const bool overlap_y = (M.t + 4) < R.b && (M.b - 1) > R.t;
		if (!overlap_y)
			return;

		ContactInfo& contact = g_Contacts[remote_id];
		if (contact.Side == 0 || g_FrameCounter - contact.LastFrame > 8)
			contact.Side = (M.l + M.r) < (R.l + R.r) ? -1 : 1;
		const int side = contact.Side;

		// pen > 0: cuantos pixeles estamos metidos dentro del otro jugador.
		const double pen = side < 0 ? M.r - (R.l - 1) : (R.r + 1) - M.l;
		const bool toward = side < 0 ? hs > 0.01 : hs < -0.01;

		if (pen + std::abs(hs) <= -1.0)
			return; // ni nos tocamos ni nos vamos a tocar este frame
		contact.LastFrame = g_FrameCounter;

		if (toward)
		{
			// Tu empujas. Avanzas mas lento y te puedes meter unos pocos pixeles: el
			// juego del otro (si tiene el plugin) lo empuja fuera, y asi avanzais los dos.
			// Si no se mueve (pared, o un jugador sin el plugin), te quedas bloqueado.
			const double room = g_Cfg.PushOverlap - pen;
			if (room <= 0.0)
			{
				SetB(mario, "hspeed", 0.0);
				if (pen > g_Cfg.PushOverlap + 1.0)
					MoveX(mario, M, side < 0 ? -(std::min)(pen - g_Cfg.PushOverlap, 3.0)
						: (std::min)(pen - g_Cfg.PushOverlap, 3.0));
			}
			else if (pen + std::abs(hs) > 0.0)
			{
				const double speed = (std::min)(std::abs(hs) * g_Cfg.PushSpeedFactor, room);
				SetB(mario, "hspeed", side < 0 ? speed : -speed);
			}
			return;
		}

		// Te empujan (o estais quietos solapados): te sales del todo hacia tu lado,
		// sin limite de velocidad para que no te atraviese aunque venga corriendo.
		// Paras en las paredes; en un precipicio caes con normalidad.
		if (pen > 0.0)
		{
			MoveX(mario, M, side < 0 ? -pen : pen);
			if (side < 0 ? hs > 0 : hs < 0)
				SetB(mario, "hspeed", 0.0);
		}
	}

	// --------------------------------------------------- tuberias y puertas
	//
	// Objetos del juego cuyo nombre parece de tuberia o puerta (se buscan una sola vez entre
	// todos los objetos del juego) mas los de PipeObjects, menos los de PipeIgnore. En cada
	// nivel se cuentan sus instancias y se escribe en mp_collision.log que objetos hay en el
	// nivel, para poder ajustar la lista si alguna tuberia no se detecta.

	struct PipeObject
	{
		double Index = -1;
		std::string Name;
		bool IsPipe = false;        // tuberia (si no, puerta u otro objeto de entrada)
		int Count = 0;              // instancias en el nivel actual
		std::string WarpVar;        // variable que dice si se puede entrar ("" = no encontrada)
		bool Described = false;     // variables ya escritas en el registro
	};
	std::vector<PipeObject> g_PipeObjects;
	bool g_PipeObjectsResolved = false;
	ULONGLONG g_PipeCensusAt = 0;   // hora del siguiente recuento (0 = ninguno pendiente)
	bool g_PipeCensusFull = false;  // el primer recuento con el nivel ya montado escribe todo
	// Cajas de las tuberias en las que se puede entrar y de las puertas del nivel actual.
	// No se mueven, asi que se guardan en cada recuento y la comprobacion es solo aritmetica.
	std::vector<Box> g_PipeBoxes;

	std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
		return s;
	}

	std::vector<std::string> SplitList(const std::string& text)
	{
		std::vector<std::string> out;
		std::stringstream ss(text);
		std::string item;
		while (std::getline(ss, item, ','))
		{
			item = Lower(Trim(item));
			if (!item.empty())
				out.push_back(item);
		}
		return out;
	}

	bool ContainsAny(const std::string& lower, std::initializer_list<const char*> keys)
	{
		for (const char* key : keys)
			if (lower.find(key) != std::string::npos)
				return true;
		return false;
	}

	void LogLong(const char* title, const std::string& text)
	{
		// El registro corta las lineas largas: se escribe en trozos.
		Log("%s", title);
		for (size_t i = 0; i < text.size(); i += 900)
			Log("  %s", text.substr(i, 900).c_str());
	}

	void ResolvePipeObjects()
	{
		if (g_PipeObjectsResolved)
			return;
		g_PipeObjectsResolved = true;
		const auto extra = SplitList(g_Cfg.PipeObjects);
		const auto ignore = SplitList(g_Cfg.PipeIgnore);
		auto listed = [](const std::vector<std::string>& list, const std::string& name) {
			return std::find(list.begin(), list.end(), name) != list.end();
		};

		int misses = 0;
		for (int i = 0; i < 20000 && misses < 64; i++)
		{
			RValue index(static_cast<double>(i));
			if (!Call("object_exists", { index }).ToBoolean())
			{
				misses++;
				continue;
			}
			misses = 0;
			const std::string name = Call("object_get_name", { index }).ToString();
			const std::string lower = Lower(name);
			const bool pipe = ContainsAny(lower, { "pipe", "tubo", "tuber" });
			const bool door = ContainsAny(lower, { "door", "puerta", "warp" });
			if ((pipe || door || listed(extra, lower)) && !listed(ignore, lower))
			{
				PipeObject p;
				p.Index = static_cast<double>(i);
				p.Name = name;
				p.IsPipe = pipe;
				g_PipeObjects.push_back(p);
			}
		}

		std::string names;
		for (auto& p : g_PipeObjects)
			names += (names.empty() ? "" : ", ") + p.Name;
		LogLong(("Objetos de tuberia/puerta (" + std::to_string(g_PipeObjects.size()) + "):").c_str(), names);
	}

	// Variable de la tuberia que dice si se puede entrar (en el .swe se guarda como "wrp").
	// Se busca una vez por objeto; si no hay ninguna, todas sus tuberias cuentan.
	void FindWarpVar(PipeObject& p, const RValue& id)
	{
		if (p.Described)
			return;
		p.Described = true;
		for (const char* var : { "wrp", "warp", "can_warp", "is_warp", "warp_pipe", "entrar" })
		{
			if (RemoteHas(id, var))
			{
				p.WarpVar = var;
				break;
			}
		}
		const std::string vars = Call("string", { Call("variable_instance_get_names", { id }) }).ToString();
		LogLong(("Variables de " + p.Name + " (entrada: " + (p.WarpVar.empty() ? "no encontrada, cuentan todas" : p.WarpVar) + "):").c_str(), vars);
	}

	// Recuento por nivel: guarda las cajas y, la primera vez que el nivel ya esta montado,
	// escribe en el registro todo lo que hay (para ajustar la deteccion si hace falta).
	void PipeCensusStep()
	{
		if (!g_PipeCensusAt || GetTickCount64() < g_PipeCensusAt)
			return;
		g_PipeCensusAt = GetTickCount64() + 2000; // se repite: hay objetos que aparecen despues
		ResolvePipeObjects();

		g_PipeBoxes.clear();
		std::string found;
		int skipped_pipes = 0;
		for (auto& p : g_PipeObjects)
		{
			RValue obj(p.Index);
			p.Count = Call("instance_number", { obj }).ToInt32();
			int used = 0;
			for (int i = 0; i < p.Count; i++)
			{
				RValue id = Call("instance_find", { obj, RValue(static_cast<double>(i)) });
				if (p.IsPipe)
				{
					FindWarpVar(p, id);
					// Tuberia de decoracion: no se puede entrar, asi que no estorba a nadie.
					if (!p.WarpVar.empty() && RemoteGet(id, p.WarpVar.c_str()) == 0.0)
					{
						skipped_pipes++;
						continue;
					}
				}
				else if (!RemoteGet(id, "visible"))
				{
					continue; // puerta P sin activar, por ejemplo
				}
				const Box b{ RemoteGet(id, "bbox_left"), RemoteGet(id, "bbox_top"), RemoteGet(id, "bbox_right"), RemoteGet(id, "bbox_bottom") };
				if (b.Valid())
				{
					g_PipeBoxes.push_back(b);
					used++;
				}
			}
			if (p.Count > 0)
				found += (found.empty() ? "" : ", ") + p.Name + " x" + std::to_string(used) +
					(used != p.Count ? "/" + std::to_string(p.Count) : "");
		}

		if (!g_PipeCensusFull)
			return;
		const int n = Call("instance_number", { RValue(ALL_INSTANCES) }).ToInt32();
		if (n < 10)
			return; // el nivel aun se esta montando: se escribe en el siguiente recuento
		g_PipeCensusFull = false;
		Log("Tuberias/puertas con las que no hay colision: %s (tuberias de decoracion ignoradas: %d)",
			found.empty() ? "ninguna" : found.c_str(), skipped_pipes);

		std::map<double, int> per_object;
		for (int i = 0; i < n; i++)
		{
			RValue id = Call("instance_find", { RValue(ALL_INSTANCES), RValue(static_cast<double>(i)) });
			per_object[RemoteGet(id, "object_index")]++;
		}
		std::string all;
		for (auto& [obj, count] : per_object)
			all += (all.empty() ? "" : ", ") + Call("object_get_name", { RValue(obj) }).ToString() + " x" + std::to_string(count);
		LogLong(("Objetos en el nivel (" + std::to_string(n) + " instancias):").c_str(), all);
	}

	bool NearPipeOrDoor(const Box& b)
	{
		const double m = g_Cfg.PipeDistance;
		for (const Box& p : g_PipeBoxes)
		{
			if (b.l - m <= p.r && b.r + m >= p.l && b.t - m <= p.b && b.b + m >= p.t)
				return true;
		}
		return false;
	}

	// Memoria por pareja (tu personaje con cada remoto) para no empujar de golpe al volver la colision.
	struct PairInfo
	{
		uint64_t LastResolved = 0;
		uint64_t LastSuppressed = 0;
		bool Ghost = false;
	};
	std::map<int64_t, PairInfo> g_Pairs;

	bool Overlaps(const Box& a, const Box& b)
	{
		return a.l < b.r && a.r > b.l && a.t < b.b && a.b > b.t;
	}

	// La colision de la sala: desactivada por el anfitrion o en los 3 s de despues de "YA!".
	bool CollisionAllowedNow()
	{
		if (!g_Cfg.Enabled)
			return false;
		if (!g_RoomCol.InRoom)
			return true;
		if (!g_RoomCol.On)
			return false;
		return !g_RoomCol.ActiveAt || GetTickCount64() >= g_RoomCol.ActiveAt;
	}

	// Definidas mas abajo (diagnostico).
	bool DiagOpen();
	void Diag(const std::string& line);
	std::string Num(double v);

	void RunCollision(CInstance* mario)
	{
		ResolveAssets();
		if (IsPaused())
			return;

		if (g_FrameCounter % 60 == 0)
		{
			DiscoverRemoteObjects();
			std::erase_if(g_Contacts, [](const auto& c) { return g_FrameCounter - c.second.LastFrame > 600; });
			std::erase_if(g_Pairs, [](const auto& p) {
				return g_FrameCounter - (std::max)(p.second.LastResolved, p.second.LastSuppressed) > 600; });
		}
		if (g_RemoteObjects.empty())
			return;

		const double my_id = GetB(mario, "id");
		const Box M{ GetB(mario, "bbox_left"), GetB(mario, "bbox_top"), GetB(mario, "bbox_right"), GetB(mario, "bbox_bottom") };
		const bool pipes_rule = g_RoomCol.InRoom && g_RoomCol.PipesDoors && !g_PipeBoxes.empty();

		for (int64_t obj : g_RemoteObjects)
		{
			RValue obj_rv(static_cast<double>(obj));
			int count = Call("instance_number", { obj_rv }).ToInt32();
			for (int i = 0; i < count; i++)
			{
				RValue id = Call("instance_find", { obj_rv, RValue(static_cast<double>(i)) });
				if (id.ToDouble() == my_id || !RemoteHas(id, "net_peer_id"))
					continue;
				if (!RemoteGet(id, "visible"))
					continue;
				if (!g_MyPeerId.empty())
				{
					// net_peer_id puede ser numero o texto segun la version del mod.
					RValue peer = Call("variable_instance_get", { id, RValue("net_peer_id") });
					if (peer.m_Kind == VALUE_STRING ? peer.ToString() == g_MyPeerId
						: peer.ToDouble() == std::strtod(g_MyPeerId.c_str(), nullptr))
						continue;
				}

				Box R = RemoteBox(id);
				if (!R.Valid())
					continue;

				const int64_t key = static_cast<int64_t>(id.ToDouble());
				PairInfo& pair = g_Pairs[key];

				// Sala con "sin colision cerca de tuberias y puertas": si cualquiera de los dos
				// esta junto a una, no hay colision entre ellos (asi nadie tapa la entrada).
				if (pipes_rule && (NearPipeOrDoor(M) || NearPipeOrDoor(R)))
				{
					if (pair.LastSuppressed + 1 < g_FrameCounter && (g_Cfg.Debug || DiagOpen()))
						Log("Sin colision con id=%.0f: tuberia o puerta cerca", id.ToDouble());
					pair.LastSuppressed = g_FrameCounter;
					continue;
				}

				// Si la colision vuelve (fin de los 3 s, salida de una tuberia, el otro reaparece)
				// y ya estais uno dentro del otro, no se empuja de golpe: se ignora hasta que os
				// separeis.
				const bool resumed = pair.LastResolved == 0 || g_FrameCounter - pair.LastResolved > 10 ||
					pair.LastSuppressed > pair.LastResolved;
				if ((pair.Ghost || resumed) && Overlaps(M, R))
				{
					if (!pair.Ghost && (g_Cfg.Debug || DiagOpen()))
						Log("Solapado con id=%.0f al volver la colision: se atraviesa hasta separarse", id.ToDouble());
					pair.Ghost = true;
					pair.LastResolved = g_FrameCounter;
					continue;
				}
				pair.Ghost = false;
				pair.LastResolved = g_FrameCounter;

				if (DiagOpen() && g_FrameCounter % 180 == 0)
					Diag("remoto id=" + Num(id.ToDouble()) + " peer=" + Call("string", { Call("variable_instance_get", { id, RValue("net_peer_id") }) }).ToString() +
						" visible=" + Num(RemoteGet(id, "visible")) + " x=" + Num(RemoteGet(id, "x")) + " y=" + Num(RemoteGet(id, "y")));
				const double dx = RemoteGet(id, "x") - RemoteGet(id, "xprevious");
				const double dy = RemoteGet(id, "y") - RemoteGet(id, "yprevious");
				ResolveAgainst(mario, static_cast<int64_t>(id.ToDouble()), R, dx, dy);

				if (g_Cfg.Debug && g_FrameCounter % 120 == 0)
					Log("Remoto id=%.0f caja=(%.0f,%.0f)-(%.0f,%.0f)", id.ToDouble(), R.l, R.t, R.r, R.b);
			}
		}
	}

	// ------------------------------------------------------------ diagnostico
	//
	// Diagnostic=1 en mp_collision.cfg escribe mp_diag.log con:
	//  - cada evento de codigo la primera vez que se ejecuta, con la sala actual;
	//  - las variables de los objetos "de niveles" (descarga, busqueda, levelmanager...) al crearse;
	//  - las variables globales que cambian en cada cambio de sala;
	//  - con F9 o Ctrl+Shift+D: todos los objetos de la sala y las globales que cambiaron.
	// Sirve para descubrir como abre la 3.5.1 un nivel por ID y como detecta la meta.

	std::ofstream g_Diag;
	std::set<std::string> g_SeenCode;
	std::map<std::string, std::string> g_GlobalSnapshot;
	double g_LastRoom = -1;
	ULONGLONG g_DiagStart = 0;
	bool g_F9Down = false;

	bool DiagOpen() { return g_Diag.is_open(); }

	void Diag(const std::string& line)
	{
		if (!g_Diag.is_open())
			return;
		const double t = (GetTickCount64() - g_DiagStart) / 1000.0;
		g_Diag << "[" << std::fixed << std::setprecision(2) << t << "s] " << line << '\n';
		g_Diag.flush();
	}

	std::string ValueToString(const RValue& value)
	{
		std::string s = Call("string", { value }).ToString();
		if (s.size() > 120)
			s = s.substr(0, 117) + "...";
		return s;
	}

	std::string CurrentRoomName()
	{
		CInstance* global = nullptr;
		if (!AurieSuccess(g_Yytk->GetGlobalInstance(&global)))
			return "?";
		RValue room;
		if (!AurieSuccess(g_Yytk->GetBuiltin("room", global, NULL_INDEX, room)))
			return "?";
		return Call("room_get_name", { room }).ToString();
	}

	bool InterestingName(std::string name)
	{
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::tolower(c); });
		for (const char* key : { "level", "nivel", "download", "descarg", "search", "busc", "load", "online",
			"course", "_id", "goal", "meta", "clear", "nm_", "bot" })
		{
			if (name.find(key) != std::string::npos)
				return true;
		}
		return false;
	}

	// Lista "nombre = valor" de las variables de una instancia (o del global).
	std::vector<std::pair<std::string, std::string>> DumpVariables(const RValue& target)
	{
		std::vector<std::pair<std::string, std::string>> out;
		RValue names = Call("variable_instance_get_names", { target });
		const int count = Call("array_length", { names }).ToInt32();
		for (int i = 0; i < count && i < 4000; i++)
		{
			std::string name = Call("array_get", { names, RValue(static_cast<double>(i)) }).ToString();
			RValue value = Call("variable_instance_get", { target, RValue(name.c_str()) });
			out.emplace_back(name, ValueToString(value));
		}
		return out;
	}

	void DumpInstance(CInstance* inst, const char* reason)
	{
		RValue rv = inst->ToRValue();
		const double obj = GetB(inst, "object_index");
		std::string obj_name = Call("object_get_name", { RValue(obj) }).ToString();
		Diag(std::string("  -- variables de ") + obj_name + " (" + reason + ")");
		for (auto& [name, value] : DumpVariables(rv))
			Diag("     " + name + " = " + value);
	}

	void DiffGlobals(const char* reason)
	{
		CInstance* global = nullptr;
		if (!AurieSuccess(g_Yytk->GetGlobalInstance(&global)) || !global)
			return;

		auto vars = DumpVariables(global->ToRValue());
		const bool first = g_GlobalSnapshot.empty();
		int changed = 0;
		for (auto& [name, value] : vars)
		{
			auto it = g_GlobalSnapshot.find(name);
			if (!first && (it == g_GlobalSnapshot.end() || it->second != value))
			{
				Diag("  global." + name + ": " + (it == g_GlobalSnapshot.end() ? "(nueva)" : it->second) + " -> " + value);
				changed++;
			}
			g_GlobalSnapshot[name] = value;
		}
		Diag(std::string("  ") + reason + ": " + std::to_string(vars.size()) + " globales, " +
			(first ? std::string("instantanea inicial") : std::to_string(changed) + " cambiaron"));
	}

	void DumpRoomObjects()
	{
		std::map<std::string, int> counts;
		const int n = Call("instance_number", { RValue(ALL_INSTANCES) }).ToInt32();
		for (int i = 0; i < n; i++)
		{
			RValue id = Call("instance_find", { RValue(ALL_INSTANCES), RValue(static_cast<double>(i)) });
			std::string name = Call("object_get_name", { RValue(RemoteGet(id, "object_index")) }).ToString();
			counts[name]++;
			if (InterestingName(name) && counts[name] == 1)
			{
				Diag("  -- variables de " + name + " (F9)");
				for (auto& [var, value] : DumpVariables(id))
					Diag("     " + var + " = " + value);
			}
		}
		std::string line = "  objetos en sala:";
		for (auto& [name, c] : counts)
			line += " " + name + "x" + std::to_string(c);
		Diag(line);
	}

	void FrameCallback(FWFrame& ctx)
	{
		(void)ctx;
		if (!g_Diag.is_open())
			return;

		CInstance* global = nullptr;
		RValue room;
		if (AurieSuccess(g_Yytk->GetGlobalInstance(&global)) &&
			AurieSuccess(g_Yytk->GetBuiltin("room", global, NULL_INDEX, room)) &&
			room.ToDouble() != g_LastRoom)
		{
			g_LastRoom = room.ToDouble();
			Diag("==== SALA: " + CurrentRoomName());
			DiffGlobals("cambio de sala");
		}

		// F9 (Fn+F9 en laptops) o Ctrl+Shift+D, solo con la ventana del juego activa.
		DWORD fg_pid = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &fg_pid);
		const bool focused = fg_pid == GetCurrentProcessId();
		const bool ctrl_shift_d = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
			(GetAsyncKeyState('D') & 0x8000);
		const bool f9 = focused && (((GetAsyncKeyState(VK_F9) & 0x8000) != 0) || ctrl_shift_d);
		if (f9 && !g_F9Down)
		{
			Diag("==== F9 en sala " + CurrentRoomName());
			DumpRoomObjects();
			DiffGlobals("F9");
		}
		g_F9Down = f9;
	}

	void DiagCodeEvent(CodeEvent& ctx, CInstance* self, const char* name)
	{
		if (!g_SeenCode.insert(name).second)
			return; // ya registrado
		Diag(std::string(name) + "   [sala " + CurrentRoomName() + "]");

		const std::string s(name);
		if (s.find("_Create_") != std::string::npos && InterestingName(s) && self)
		{
			if (!ctx.CalledOriginal())
				ctx.Call();
			DumpInstance(self, "al crearse");
		}
	}

	// ------------------------------------------------------------ partidas (salas)
	//
	// Todos los niveles en linea se juegan en la sala rm_guardabot_play, elegidos por
	// ID, por categoria o desde el desafio; el juego deja el nivel descargado en
	// global.nm_play y su ID en global.level_id. Por eso:
	//  - CAPTURA: al entrar a rm_guardabot_play guardamos esas globales (instantanea).
	//  - CARGA: en otro juego ponemos las mismas globales y vamos a rm_guardabot_play;
	//    no hace falta buscar ni descargar el nivel.
	//  - CONGELAR: mientras dura la presentacion del nivel (obj_mariostart) el juego
	//    ya tiene todo detenido; la alargamos hasta la hora de salida comun.
	//  - META: los objetos obj_player_goal_* se crean al tocar la meta.
	//
	// Prueba local (sin red): Ctrl+Shift+L carga la ultima instantanea congelada con
	// cuenta atras de 3 s; Ctrl+Shift+W simula que gano otro jugador.

	// levelguardabot y last_level: el mod de SashaAnt las usa (junto con level_id y
	// level_name) para saber en que nivel esta cada jugador y solo muestra a los que
	// coinciden. levelguardabot queda con el nivel de demostracion de la pantalla de
	// titulo, distinto en cada PC, asi que se copia tambien la del anfitrion.
	const char* const LEVEL_GLOBALS[] = {
		"nm_play", "level_id", "nm_id", "level_name", "author", "desc", "intentos",
		"record", "nrecord", "tag1_pub", "tag2_pub", "style_course", "mariostart",
		"levelguardabot", "last_level"
	};

	std::string GlobalString(const char* name)
	{
		if (!Call("variable_global_exists", { RValue(name) }).ToBoolean())
			return "(no existe)";
		return Call("string", { Call("variable_global_get", { RValue(name) }) }).ToString();
	}

	// Lo que el mod ve como "nivel actual", para comparar las dos PC en los registros.
	void LogModLevelKey(const char* when)
	{
		Log("Nivel segun el mod (%s): level_id=%s | level_name=%s | levelguardabot=%s | last_level=%s",
			when, GlobalString("level_id").c_str(), GlobalString("level_name").c_str(),
			GlobalString("levelguardabot").c_str(), GlobalString("last_level").c_str());
	}
	constexpr double INTRO_HOLD_FRAMES = 15.0;

	struct Snapshot
	{
		std::string LevelId;
		std::vector<std::pair<std::string, RValue>> Globals;
	};

	struct MatchState
	{
		std::string Room;
		bool Applying = false;          // vamos camino de rm_guardabot_play por una instantanea
		bool Frozen = false;            // presentacion retenida hasta la salida
		ULONGLONG GoAt = 0;             // hora local de salida (0 = esperando orden)
		ULONGLONG GoShownUntil = 0;     // mostrar "YA" un momento
		ULONGLONG StartedAt = 0;
		bool PlayerLocked = false;      // perdedores: el personaje deja de moverse
		std::string Banner;             // texto grande en pantalla
		ULONGLONG BannerUntil = 0;
		ULONGLONG ReturnAt = 0;         // volver al menu de niveles
		bool ReachedGoal = false;
		std::map<int, bool> Keys;
		// Sala del launcher
		bool InRoom = false;
		bool IsHost = false;
		bool CanStart = false;          // la sala esta esperando nivel (fase "lobby")
		bool Active = false;            // hay una partida de sala en curso
		ULONGLONG PendingGoAt = 0;      // "go" recibido antes de terminar de cargar
		std::string MatchLevelId;       // nivel de la carrera en curso (anfitrion)
	} g_Match;

	std::string Num(double v)
	{
		char b[64];
		snprintf(b, sizeof(b), "%.17g", v);
		return b;
	}

	const RValue* MsgGet(const std::vector<std::pair<std::string, RValue>>& msg, const char* key)
	{
		for (auto& [k, v] : msg)
			if (k == key) return &v;
		return nullptr;
	}

	std::string MsgString(const std::vector<std::pair<std::string, RValue>>& msg, const char* key)
	{
		const RValue* v = MsgGet(msg, key);
		return v ? v->ToString() : std::string();
	}

	double MsgNumber(const std::vector<std::pair<std::string, RValue>>& msg, const char* key)
	{
		const RValue* v = MsgGet(msg, key);
		return v ? v->ToDouble() : 0.0;
	}

	std::string JsonEscape(const std::string& s)
	{
		std::string out;
		out.reserve(s.size() + 8);
		for (unsigned char c : s)
		{
			switch (c)
			{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
				else out += static_cast<char>(c);
			}
		}
		return out;
	}

	// Lector JSON minimo para {"clave": "texto" | numero, ...}
	bool ParseFlatJson(const std::string& text, std::vector<std::pair<std::string, RValue>>& out, std::string& level_id)
	{
		size_t i = 0;
		auto skip = [&] { while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) i++; };
		auto read_string = [&](std::string& s) -> bool {
			if (text[i] != '"') return false;
			i++;
			while (i < text.size() && text[i] != '"')
			{
				char c = text[i++];
				if (c != '\\') { s += c; continue; }
				if (i >= text.size()) return false;
				char e = text[i++];
				switch (e)
				{
				case 'n': s += '\n'; break;
				case 'r': s += '\r'; break;
				case 't': s += '\t'; break;
				case 'u':
				{
					unsigned cp = std::stoul(text.substr(i, 4), nullptr, 16);
					i += 4;
					if (cp < 0x80) s += static_cast<char>(cp);
					else if (cp < 0x800) { s += static_cast<char>(0xC0 | (cp >> 6)); s += static_cast<char>(0x80 | (cp & 0x3F)); }
					else { s += static_cast<char>(0xE0 | (cp >> 12)); s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); s += static_cast<char>(0x80 | (cp & 0x3F)); }
					break;
				}
				default: s += e;
				}
			}
			i++;
			return true;
		};

		skip();
		if (i >= text.size() || text[i++] != '{') return false;
		while (true)
		{
			skip();
			if (i >= text.size()) return false;
			if (text[i] == '}') break;
			std::string key;
			if (!read_string(key)) return false;
			skip();
			if (text[i++] != ':') return false;
			skip();
			if (text[i] == '"')
			{
				std::string value;
				if (!read_string(value)) return false;
				if (key == "level_id") level_id = value;
				out.emplace_back(key, RValue(value.c_str()));
			}
			else
			{
				size_t end = text.find_first_of(",}", i);
				out.emplace_back(key, RValue(std::strtod(text.substr(i, end - i).c_str(), nullptr)));
				i = end;
			}
			skip();
			if (text[i] == ',') i++;
		}
		return true;
	}

	fs::path SnapshotPath() { return g_GameDir / "mp_level_snapshot.json"; }

	struct Captured { std::string LevelId, LevelName; };

	Captured CaptureLevel()
	{
		std::ostringstream json;
		json << "{";
		bool first = true;
		std::string level_id, level_name;
		size_t data_size = 0;
		for (const char* name : LEVEL_GLOBALS)
		{
			if (!Call("variable_global_exists", { RValue(name) }).ToBoolean())
				continue;
			RValue v = Call("variable_global_get", { RValue(name) });
			json << (first ? "" : ",") << "\n  \"" << name << "\": ";
			first = false;
			if (v.m_Kind == VALUE_STRING)
			{
				std::string s = v.ToString();
				if (std::strcmp(name, "level_id") == 0) level_id = s;
				if (std::strcmp(name, "level_name") == 0) level_name = s;
				if (std::strcmp(name, "nm_play") == 0) data_size = s.size();
				json << '"' << JsonEscape(s) << '"';
			}
			else
			{
				char b[64];
				snprintf(b, sizeof(b), "%.17g", v.ToDouble());
				json << b;
			}
		}
		json << "\n}\n";

		std::ofstream out(SnapshotPath(), std::ios::binary | std::ios::trunc);
		out << json.str();
		Log("Nivel capturado: %s (datos del nivel: %zu bytes) -> mp_level_snapshot.json", level_id.c_str(), data_size);
		return { level_id, level_name };
	}

	bool LoadSnapshotAndGo(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in)
		{
			Log("No hay %s: entra antes a un nivel para capturarlo.", path.filename().string().c_str());
			return false;
		}
		std::stringstream buffer;
		buffer << in.rdbuf();
		Snapshot snap;
		if (!ParseFlatJson(buffer.str(), snap.Globals, snap.LevelId) || snap.LevelId.empty())
		{
			Log("%s no es valido.", path.filename().string().c_str());
			return false;
		}

		for (auto& [name, value] : snap.Globals)
			Call("variable_global_set", { RValue(name.c_str()), value });

		const double room = AssetIndex("rm_guardabot_play");
		if (room < 0)
		{
			Log("No se encontro la sala rm_guardabot_play.");
			return false;
		}
		g_Match.Applying = true;
		g_Match.GoAt = 0;
		g_Match.PlayerLocked = false;
		g_Match.ReachedGoal = false;
		g_Match.ReturnAt = 0; // una vuelta al menu pendiente (partida cancelada) ya no vale
		// Si salimos desde dentro de un nivel, el juego no hace su salida normal y la musica
		// y los sonidos del nivel anterior seguirian sonando encima del nuevo: se paran aqui.
		// El nivel nuevo arranca su propia musica.
		if (g_Match.Room == "rm_guardabot_play")
		{
			Call("audio_stop_all", {});
			Log("Cambio de nivel desde dentro de otro: audio del nivel anterior detenido.");
		}
		Call("room_goto", { RValue(room) });
		Log("Cargando nivel %s para todos...", snap.LevelId.c_str());
		return true;
	}

	// Carga de nivel pedida justo despues de otro cambio de sala (el anfitrion salio y entro a
	// otro nivel muy rapido): se espera a que la sala anterior termine de arrancar, para no
	// encadenar dos cambios de sala en el mismo instante.
	ULONGLONG g_LastRoomChangeAt = 0;
	ULONGLONG g_PendingLoadAt = 0;
	constexpr ULONGLONG ROOM_SETTLE_MS = 1000;

	// Mientras estemos congelados, las alarmas de la presentacion no llegan a cero.
	void HoldIntro()
	{
		for (const char* obj_name : { "obj_mariostart", "obj_mariostart_m" })
		{
			const double obj = AssetIndex(obj_name);
			if (obj < 0)
				continue;
			const int n = Call("instance_number", { RValue(obj) }).ToInt32();
			for (int i = 0; i < n; i++)
			{
				RValue id = Call("instance_find", { RValue(obj), RValue(static_cast<double>(i)) });
				CInstance* inst = nullptr;
				if (!AurieSuccess(g_Yytk->GetInstanceObject(id.ToInt32(), inst)) || !inst)
					continue;
				for (int a = 0; a < 12; a++)
				{
					RValue alarm;
					if (!AurieSuccess(g_Yytk->GetBuiltin("alarm", inst, a, alarm)))
						continue;
					const double frames = alarm.ToDouble();
					if (frames > 0 && frames < INTRO_HOLD_FRAMES)
					{
						RValue hold(INTRO_HOLD_FRAMES);
						g_Yytk->SetBuiltin("alarm", inst, a, hold);
					}
				}
			}
		}
	}

	bool KeyPressed(int vk_letter)
	{
		DWORD fg_pid = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &fg_pid);
		const bool down = fg_pid == GetCurrentProcessId() &&
			(GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
			(GetAsyncKeyState(vk_letter) & 0x8000);
		const bool was = g_Match.Keys[vk_letter];
		g_Match.Keys[vk_letter] = down;
		return down && !was;
	}

	// Textos del juego en el idioma elegido en el launcher (es / en / pt / ru).
	std::string g_Lang = "es";
	enum class Txt { Waiting, Go, Victory, Cancelled, CollisionIn, CollisionOn };
	std::string T(Txt id, const std::string& name = "")
	{
		// El ruso va como u8"" (UTF-8): asi no hay que escribir cada letra con \x.
		static const char* const WAITING[] = { "Esperando a los dem\xC3\xA1s jugadores...", "Waiting for the other players...", "Aguardando os outros jogadores...",
			reinterpret_cast<const char*>(u8"\u041E\u0436\u0438\u0434\u0430\u043D\u0438\u0435 \u0434\u0440\u0443\u0433\u0438\u0445 \u0438\u0433\u0440\u043E\u043A\u043E\u0432...") };
		static const char* const GO[] = { "\xC2\xA1YA!", "GO!", "J\xC3\x81!", reinterpret_cast<const char*>(u8"\u0421\u0422\u0410\u0420\u0422!") };
		static const char* const VICTORY[] = { " Victoria!", " Victory!", " Vit\xC3\xB3ria!", reinterpret_cast<const char*>(u8" \u2014 \u043F\u043E\u0431\u0435\u0434\u0430!") };
		static const char* const CANCELLED[] = { "Partida cancelada", "Match cancelled", "Partida cancelada",
			reinterpret_cast<const char*>(u8"\u041C\u0430\u0442\u0447 \u043E\u0442\u043C\u0435\u043D\u0451\u043D") };
		static const char* const COLLISION_IN[] = { "Colisi\xC3\xB3n en ", "Collision in ", "Colis\xC3\xA3o em ",
			reinterpret_cast<const char*>(u8"\u0421\u0442\u043E\u043B\u043A\u043D\u043E\u0432\u0435\u043D\u0438\u044F \u0447\u0435\u0440\u0435\u0437 ") };
		static const char* const COLLISION_ON[] = { "\xC2\xA1" "Colisi\xC3\xB3n activada!", "Collision on!", "Colis\xC3\xA3o ativada!",
			reinterpret_cast<const char*>(u8"\u0421\u0442\u043E\u043B\u043A\u043D\u043E\u0432\u0435\u043D\u0438\u044F \u0432\u043A\u043B\u044E\u0447\u0435\u043D\u044B!") };
		const int l = g_Lang == "en" ? 1 : g_Lang == "pt" ? 2 : g_Lang == "ru" ? 3 : 0;
		switch (id)
		{
		case Txt::Waiting: return WAITING[l];
		case Txt::Go: return GO[l];
		case Txt::Victory: return name + VICTORY[l];
		case Txt::Cancelled: return CANCELLED[l];
		case Txt::CollisionIn: return COLLISION_IN[l] + name;
		case Txt::CollisionOn: return COLLISION_ON[l];
		}
		return "";
	}

	void ShowBanner(const std::string& text, ULONGLONG ms)
	{
		g_Match.Banner = text;
		g_Match.BannerUntil = GetTickCount64() + ms;
	}

	// Alguien gano: los demas se quedan quietos, todos ven el nombre y vuelven al menu.
	// Desafio Super Mario: si gana otro jugador de la sala, el nivel tambien cuenta como
	// superado para el anfitrion (si sigue dentro del nivel). Lo hacemos llevando a su
	// personaje hasta la meta de su propio nivel: el juego lo completa de forma normal
	// (bandera, castillo o cinta), muestra la valoracion y pasa al siguiente nivel.
	struct AutoClear
	{
		bool Pending = false;
		ULONGLONG NextTry = 0;
		int Attempt = 0;
		ULONGLONG GiveUpAt = 0;
	} g_AutoClear;

	bool InChallenge();

	bool TeleportPlayerToGoal(int attempt)
	{
		// Objetos de meta, en orden de preferencia. Cada intento prueba el siguiente tipo.
		static const char* const GOALS[] = {
			"obj_axe_smw", "obj_goalgate_tape", "obj_goalcard", "obj_flagpole", "obj_goalgate"
		};
		const char* player_names[] = { "obj_mario", "obj_marioU" };
		CInstance* player = nullptr;
		for (const char* pn : player_names)
		{
			const double obj = AssetIndex(pn);
			if (obj < 0 || Call("instance_number", { RValue(obj) }).ToInt32() == 0)
				continue;
			RValue id = Call("instance_find", { RValue(obj), RValue(0.0) });
			if (AurieSuccess(g_Yytk->GetInstanceObject(id.ToInt32(), player)) && player)
				break;
			player = nullptr;
		}
		if (!player)
			return false; // muerto o reapareciendo: se reintenta

		int tried = 0;
		for (const char* goal_name : GOALS)
		{
			const double obj = AssetIndex(goal_name);
			if (obj < 0)
				continue;
			const int n = Call("instance_number", { RValue(obj) }).ToInt32();
			if (n == 0)
				continue;
			if (tried++ < attempt)
				continue; // este tipo ya se probo sin exito

			// La instancia mas cercana al jugador.
			const double px = GetB(player, "x"), py = GetB(player, "y");
			RValue best;
			double best_d = 1e18;
			for (int i = 0; i < n; i++)
			{
				RValue id = Call("instance_find", { RValue(obj), RValue(static_cast<double>(i)) });
				const double dx = RemoteGet(id, "x") - px, dy = RemoteGet(id, "y") - py;
				if (dx * dx + dy * dy < best_d) { best_d = dx * dx + dy * dy; best = id; }
			}
			const double cx = (RemoteGet(best, "bbox_left") + RemoteGet(best, "bbox_right")) / 2;
			const double cy = (RemoteGet(best, "bbox_top") + RemoteGet(best, "bbox_bottom")) / 2;
			const double ox = GetB(player, "x") - (GetB(player, "bbox_left") + GetB(player, "bbox_right")) / 2;
			const double oy = GetB(player, "y") - (GetB(player, "bbox_top") + GetB(player, "bbox_bottom")) / 2;
			SetB(player, "hspeed", 0.0);
			SetB(player, "vspeed", 0.0);
			SetB(player, "x", cx + ox);
			SetB(player, "y", cy + oy);
			Log("Desafio: victoria de la sala, llevando al jugador a %s", goal_name);
			return true;
		}

		// Ninguna meta conocida: buscamos en la sala cualquier objeto de meta.
		const int n = Call("instance_number", { RValue(ALL_INSTANCES) }).ToInt32();
		for (int i = 0; i < n; i++)
		{
			RValue id = Call("instance_find", { RValue(ALL_INSTANCES), RValue(static_cast<double>(i)) });
			std::string name = Call("object_get_name", { RValue(RemoteGet(id, "object_index")) }).ToString();
			std::string lower = name;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
			const bool goal_like = (lower.find("goal") != std::string::npos || lower.find("flagpole") != std::string::npos ||
				lower.find("axe") != std::string::npos) && lower.find("player_goal") == std::string::npos &&
				lower.find("score") == std::string::npos;
			if (!goal_like || tried++ < attempt)
				continue;
			const double cx = (RemoteGet(id, "bbox_left") + RemoteGet(id, "bbox_right")) / 2;
			const double cy = (RemoteGet(id, "bbox_top") + RemoteGet(id, "bbox_bottom")) / 2;
			const double ox = GetB(player, "x") - (GetB(player, "bbox_left") + GetB(player, "bbox_right")) / 2;
			const double oy = GetB(player, "y") - (GetB(player, "bbox_top") + GetB(player, "bbox_bottom")) / 2;
			SetB(player, "hspeed", 0.0);
			SetB(player, "vspeed", 0.0);
			SetB(player, "x", cx + ox);
			SetB(player, "y", cy + oy);
			Log("Desafio: victoria de la sala, llevando al jugador a %s (busqueda general)", name.c_str());
			return true;
		}
		return false;
	}

	void AutoClearStep()
	{
		if (!g_AutoClear.Pending)
			return;
		const ULONGLONG now = GetTickCount64();
		if (g_Match.ReachedGoal || g_Match.Room != "rm_guardabot_play" || now > g_AutoClear.GiveUpAt)
		{
			if (!g_Match.ReachedGoal && g_Match.Room == "rm_guardabot_play")
				Log("Desafio: no se pudo completar el nivel automaticamente (sin meta alcanzable).");
			g_AutoClear.Pending = false; // superado, salio del nivel o se agoto el tiempo
			return;
		}
		if (now < g_AutoClear.NextTry)
			return;
		if (!TeleportPlayerToGoal(g_AutoClear.Attempt))
		{
			// Personaje muerto/reapareciendo o metas agotadas: reintentamos un poco despues,
			// empezando otra vez por la primera meta.
			g_AutoClear.Attempt = 0;
			g_AutoClear.NextTry = now + 700;
			return;
		}
		g_AutoClear.Attempt++;
		g_AutoClear.NextTry = now + 1500; // si no se completo, probamos otra meta
	}

	void OnWinner(const std::string& name, bool me)
	{
		Log("Ganador recibido: %s%s (sala=%s, desafio=%d)", name.c_str(), me ? " (yo)" : "", g_Match.Room.c_str(), InChallenge() ? 1 : 0);
		// El mismo mensaje para todos: "<nombre> Victoria!"
		ShowBanner(T(Txt::Victory, name), 6000);
		if (me)
		{
			// El ganador sigue el flujo normal del juego: pantalla de valoracion y,
			// en el Desafio Super Mario, el siguiente nivel.
			g_Match.PlayerLocked = false;
			g_Match.ReturnAt = 0;
			return;
		}
		if (InChallenge() && g_Match.Room == "rm_guardabot_play" && !g_Match.ReachedGoal)
		{
			// Desafio: la victoria cuenta tambien para ti y sigues avanzando.
			g_Match.PlayerLocked = false;
			g_Match.ReturnAt = 0;
			g_AutoClear = { true, GetTickCount64() + 1200, 0, GetTickCount64() + 30000 };
			return;
		}
		g_Match.PlayerLocked = true;
		g_Match.ReturnAt = GetTickCount64() + 6000;
	}

	bool InChallenge()
	{
		return Call("variable_global_exists", { RValue("dsm") }).ToBoolean() &&
			Call("variable_global_get", { RValue("dsm") }).ToDouble() != 0.0;
	}

	void GoToLevelMenu()
	{
		// Desde el Desafio Super Mario hay que volver a su menu (rm_DSM): la pantalla de
		// Niveles mundiales falla si global.dsm sigue activo (obj_nivelesmundiales Alarm 3).
		const double menu = AssetIndex(InChallenge() ? "rm_DSM" : "rm_niveles_mundiales");
		if (menu < 0)
			return;
		// Salir del nivel asi no pasa por la salida normal del juego, que para la musica:
		// sin esto la musica del nivel sigue sonando en el menu. El menu pone la suya.
		if (g_Match.Room == "rm_guardabot_play")
		{
			Call("audio_stop_all", {});
			Log("Vuelta al menu desde el nivel: audio del nivel detenido.");
		}
		Call("room_goto", { RValue(menu) });
	}

	void HandleLauncherMessage(const std::string& line)
	{
		std::vector<std::pair<std::string, RValue>> msg;
		std::string unused;
		if (!ParseFlatJson(line, msg, unused))
			return;
		const std::string type = MsgString(msg, "type");
		const ULONGLONG now = GetTickCount64();

		if (type == "mode")
		{
			const bool in_room = MsgNumber(msg, "inRoom") != 0, host = MsgNumber(msg, "host") != 0;
			if (in_room != g_Match.InRoom || host != g_Match.IsHost)
				Log("Sala: %s%s", in_room ? "dentro" : "fuera", host ? ", anfitrion" : "");
			g_Match.InRoom = MsgNumber(msg, "inRoom") != 0;
			g_Match.IsHost = MsgNumber(msg, "host") != 0;
			g_Match.CanStart = MsgNumber(msg, "canStart") != 0;
			const std::string lang = MsgString(msg, "lang");
			if (lang == "es" || lang == "en" || lang == "pt" || lang == "ru")
				g_Lang = lang;

			// Reglas de colision de la sala (un launcher antiguo no las manda: todo activado).
			auto flag = [&](const char* key) { const RValue* v = MsgGet(msg, key); return !v || v->ToDouble() != 0.0; };
			const bool on = flag("colOn"), grace = flag("colGrace"), pipes = flag("colPipes");
			if (g_Match.InRoom != g_RoomCol.InRoom || on != g_RoomCol.On || grace != g_RoomCol.StartGrace || pipes != g_RoomCol.PipesDoors)
			{
				if (g_Match.InRoom)
					Log("Colision de la sala: %s, sin colision 3 s tras YA=%d, sin colision en tuberias/puertas=%d",
						on ? "activada" : "DESACTIVADA", grace ? 1 : 0, pipes ? 1 : 0);
				else if (g_RoomCol.InRoom)
					Log("Fuera de la sala: colision segun mp_collision.cfg (Enabled=%d)", g_Cfg.Enabled ? 1 : 0);
			}
			g_RoomCol.InRoom = g_Match.InRoom;
			g_RoomCol.On = on;
			g_RoomCol.StartGrace = grace;
			g_RoomCol.PipesDoors = pipes;
			if (!g_RoomCol.InRoom)
				g_RoomCol.ActiveAt = g_RoomCol.AnnouncedUntil = 0;
		}
		else if (type == "load")
		{
			// Nivel del anfitrion: el launcher lo dejo en mp_level_snapshot_in.json
			g_Match.Active = true;
			g_Match.PendingGoAt = 0;
			if (g_Match.Room == "rm_guardabot_play" && g_Match.Frozen)
			{
				Bridge::Send(R"({"type":"loaded"})"); // ya estamos dentro (anfitrion)
				return;
			}
			// La partida anterior pudo cancelarse hace un momento: su vuelta al menu y su
			// auto-superado del Desafio ya no deben ocurrir dentro del nivel nuevo.
			g_Match.ReturnAt = 0;
			g_Match.PlayerLocked = false;
			g_AutoClear.Pending = false;
			if (now - g_LastRoomChangeAt < ROOM_SETTLE_MS)
			{
				g_PendingLoadAt = g_LastRoomChangeAt + ROOM_SETTLE_MS;
				Log("Nivel nuevo justo despues de un cambio de sala: se carga en %llu ms", g_PendingLoadAt - now);
				return;
			}
			g_PendingLoadAt = 0;
			LoadSnapshotAndGo(g_GameDir / "mp_level_snapshot_in.json");
		}
		else if (type == "go")
		{
			// "at": hora de salida en el reloj de esta PC (ms desde 1970), calculada por el
			// launcher con la hora del servidor. Asi, si el juego tarda en leer el mensaje
			// (por ejemplo mientras carga el nivel), la salida no se retrasa.
			double in_ms = MsgNumber(msg, "inMs");
			if (const double at_epoch = MsgNumber(msg, "at"); at_epoch > 0)
			{
				FILETIME ft;
				GetSystemTimePreciseAsFileTime(&ft);
				const double now_epoch = ((static_cast<double>(ft.dwHighDateTime) * 4294967296.0 + ft.dwLowDateTime) / 10000.0) - 11644473600000.0;
				in_ms = at_epoch - now_epoch;
			}
			in_ms = (std::max)(0.0, in_ms);
			const ULONGLONG at = now + static_cast<ULONGLONG>(in_ms);
			if (g_Match.Frozen) g_Match.GoAt = at;
			else g_Match.PendingGoAt = at;
			Log("Salida en %.0f ms", in_ms);
		}
		else if (type == "winner")
		{
			OnWinner(MsgString(msg, "name"), MsgNumber(msg, "me") != 0);
		}
		else if (type == "release")
		{
			// El launcher no va a usar el nivel capturado: seguimos jugando sin congelar.
			if (g_Match.Frozen && !g_Match.GoAt)
			{
				g_Match.Frozen = false;
				g_Match.Active = false;
				Log("Launcher: release (se juega sin carrera)");
			}
		}
		else if (type == "lobby" || type == "cancel")
		{
			Log("Launcher: %s", type.c_str());
			// Fin de la partida (o cancelada): todos fuera del nivel.
			const bool was_active = g_Match.Active;
			g_Match.Active = false;
			g_Match.Frozen = false;
			g_Match.PendingGoAt = 0;
			// "lobby" llega al terminar los resultados: no sacamos a nadie (el ganador sigue
			// en su pantalla de valoracion; los perdedores ya tienen su temporizador).
			if (type == "cancel")
			{
				g_RoomCol.ActiveAt = g_RoomCol.AnnouncedUntil = 0;
				ShowBanner(T(Txt::Cancelled), 3000);
				g_Match.PlayerLocked = false;
				g_PendingLoadAt = 0;
				if (was_active && g_Match.Room == "rm_guardabot_play" && !g_Match.ReturnAt)
					g_Match.ReturnAt = now + 1500;
			}
		}
	}

	// Usuario de la cuenta del juego (el de Niveles mundiales), para mostrarlo en la sala.
	std::string g_SentProfile;
	void SendProfileIfChanged(bool force)
	{
		if (!Bridge::Connected())
			return;
		std::string name;
		if (Call("variable_global_exists", { RValue("uss") }).ToBoolean())
		{
			RValue v = Call("variable_global_get", { RValue("uss") });
			if (v.m_Kind == VALUE_STRING)
				name = v.ToString();
		}
		if (name.empty() || (!force && name == g_SentProfile))
			return;
		g_SentProfile = name;
		Bridge::Send(R"({"type":"profile","name":")" + JsonEscape(name) + R"("})");
	}

	void PollLauncher()
	{
		std::vector<std::string> lines;
		bool just_connected = false;
		Bridge::Poll(lines, just_connected);
		if (just_connected)
		{
			Log("Conectado con el launcher.");
			Bridge::Send(R"({"type":"hello","version":1})");
			SendProfileIfChanged(true);
		}
		for (auto& line : lines)
			HandleLauncherMessage(line);
	}

	// Inicio de sala. Tambien se llama cuando la misma sala se reinicia: si un invitado
	// ya estaba dentro de un nivel, cargar el nuevo reinicia rm_guardabot_play y el nombre
	// no cambia, asi que no basta con comparar nombres.
	std::string g_LastCapturedId;

	void OnRoomStart(const std::string& room)
	{
		const ULONGLONG now = GetTickCount64();
		const bool restarted = room == g_Match.Room;
		g_Match.Room = room;
		g_LastRoomChangeAt = now;
		// Los id de instancia cambian con la sala; y en cada nivel se cuentan las tuberias.
		g_Pairs.clear();
		g_Contacts.clear();
		for (auto& p : g_PipeObjects)
			p.Count = 0;
		g_PipeBoxes.clear();
		g_PipeCensusAt = room == "rm_guardabot_play" ? now + 500 : 0;
		g_PipeCensusFull = room == "rm_guardabot_play" && !restarted;
		SendProfileIfChanged(false); // la sesion se inicia en los menus

		if (room == "rm_guardabot_play")
		{
			g_Match.ReachedGoal = false;
			LogModLevelKey(g_Match.Applying ? "cargado de la sala" : "entrada propia");
			if (g_Match.Applying)
			{
				g_Match.Applying = false;
				g_Match.Frozen = true;
				if (Bridge::Connected() && g_Match.Active)
				{
					// La hora de salida la fija el servidor.
					g_Match.GoAt = g_Match.PendingGoAt;
					g_Match.PendingGoAt = 0;
					Bridge::Send(R"({"type":"loaded"})");
				}
				else
				{
					g_Match.GoAt = now + 3000; // prueba local
				}
				Log("Nivel cargado; congelado hasta la salida.");
			}
			else
			{
				const Captured level = CaptureLevel();
				// Si la sala se reinicia con el mismo nivel (por ejemplo al perder una vida),
				// no es una eleccion nueva. Un nivel distinto (el siguiente del Desafio) si.
				const bool same_level_again = restarted && level.LevelId == g_LastCapturedId;
				g_LastCapturedId = level.LevelId;
				// El anfitrion elige nivel: en la sala, o en plena carrera si cambia a OTRO
				// nivel (Skip del Desafio, siguiente nivel, etc.). El launcher decide si arranca,
				// si cancela antes la carrera actual, o si nos libera ("release").
				const bool new_level = level.LevelId != g_Match.MatchLevelId;
				if (!same_level_again && Bridge::Connected() && g_Match.InRoom && g_Match.IsHost && !level.LevelId.empty() &&
					(g_Match.CanStart || new_level))
				{
					// El anfitrion eligio nivel: se queda congelado como los demas.
					g_Match.Active = true;
					g_Match.Frozen = true;
					g_Match.GoAt = 0;
					g_Match.MatchLevelId = level.LevelId;
					Log("Anfitrion entro al nivel %s: se envia a la sala.", level.LevelId.c_str());
					Bridge::Send(std::string(R"({"type":"captured","levelId":")") + JsonEscape(level.LevelId) +
						R"(","levelName":")" + JsonEscape(level.LevelName) + R"("})");
				}
			}
		}
		else
		{
			if (g_Match.Active && Bridge::Connected())
				Bridge::Send(R"({"type":"leftLevel"})");
			g_Match.Active = false;
			g_Match.Frozen = false;
			g_Match.PlayerLocked = false;
			g_Match.ReturnAt = 0;
			g_RoomCol.ActiveAt = g_RoomCol.AnnouncedUntil = 0;
		}
	}

	// YYToolkit abre su consola cuando quiere (a veces despues de cargar este plugin), asi
	// que la colocamos desde el bucle del juego en cuanto aparece. Cerrarla cerraria el juego.
	HWND g_PlacedConsole = nullptr;
	void PlaceConsole()
	{
		if (g_Cfg.ConsoleMode == "normal")
			return;
		HWND console = GetConsoleWindow();
		if (!console || console == g_PlacedConsole)
			return;
		g_PlacedConsole = console;
		if (g_Cfg.ConsoleMode == "hidden")
		{
			ShowWindow(console, SW_HIDE);
			return;
		}
		// Pequena, en la esquina inferior derecha del area de trabajo, sin quitar el foco al juego.
		RECT work{};
		SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
		const int w = 520, h = 240;
		SetWindowPos(console, HWND_BOTTOM, work.right - w - 8, work.bottom - h - 8, w, h, SWP_NOACTIVATE);
		Log("Consola de YYToolkit colocada en la esquina (ConsoleMode=%s).", g_Cfg.ConsoleMode.c_str());
	}

	void MatchStep()
	{
		const ULONGLONG now = GetTickCount64();
		PlaceConsole();
		PollLauncher();
		const std::string room = CurrentRoomName();

		if (room != g_Match.Room)
			OnRoomStart(room);

		if (g_Match.Frozen)
		{
			HoldIntro();
			if (g_Match.GoAt && now >= g_Match.GoAt)
			{
				g_Match.Frozen = false;
				g_Match.StartedAt = now;
				g_Match.GoShownUntil = now + 900;
				// Todos salen de la misma casilla: con la opcion activada, la colision empieza 3 s despues.
				if (g_Match.Active && g_RoomCol.InRoom && g_RoomCol.On && g_RoomCol.StartGrace)
				{
					g_RoomCol.ActiveAt = now + START_GRACE_MS;
					g_RoomCol.AnnouncedUntil = g_RoomCol.ActiveAt + 1200;
					g_RoomCol.LoggedOn = false;
					Log("SALIDA (colision dentro de %llu ms)", START_GRACE_MS);
				}
				else
				{
					g_RoomCol.ActiveAt = g_RoomCol.AnnouncedUntil = 0;
					Log("SALIDA");
				}
			}
		}

		AutoClearStep();
		PipeCensusStep();
		if (g_RoomCol.ActiveAt && now >= g_RoomCol.ActiveAt && !g_RoomCol.LoggedOn)
		{
			g_RoomCol.LoggedOn = true;
			Log("Colision activada");
		}

		if (g_PendingLoadAt && now >= g_PendingLoadAt)
		{
			g_PendingLoadAt = 0;
			// Solo un "cancel" anula la carga pendiente; salir a un menu mientras tanto no.
			g_Match.Active = true;
			LoadSnapshotAndGo(g_GameDir / "mp_level_snapshot_in.json");
		}

		if (g_Match.ReturnAt && now >= g_Match.ReturnAt)
		{
			g_Match.ReturnAt = 0;
			g_Match.PlayerLocked = false;
			g_Match.Active = false;
			GoToLevelMenu();
		}

		// Atajos de prueba local, solo sin launcher conectado.
		const bool load_key = KeyPressed('L');
		const bool win_key = KeyPressed('W');
		if (!Bridge::Connected())
		{
			if (load_key)
				LoadSnapshotAndGo(SnapshotPath());
			if (win_key)
				OnWinner("Jugador", false);
		}
	}

	void DrawCenteredText(const std::string& text, double scale, double y_factor, double color, double outline = -1, double thickness = 3)
	{
		const double w = Call("display_get_gui_width", {}).ToDouble();
		const double h = Call("display_get_gui_height", {}).ToDouble();
		const RValue old_color = Call("draw_get_colour", {});
		const RValue old_alpha = Call("draw_get_alpha", {});
		Call("draw_set_halign", { RValue(1.0) }); // fa_center
		Call("draw_set_valign", { RValue(1.0) }); // fa_middle
		Call("draw_set_alpha", { RValue(1.0) });
		const double x = w / 2, y = h * y_factor;
		// sombra
		Call("draw_set_colour", { RValue(0.0) });
		Call("draw_text_transformed", { RValue(x + thickness + 2), RValue(y + thickness + 2), RValue(text.c_str()), RValue(scale), RValue(scale), RValue(0.0) });
		// contorno
		if (outline >= 0)
		{
			Call("draw_set_colour", { RValue(outline) });
			for (int dx = -1; dx <= 1; dx++)
				for (int dy = -1; dy <= 1; dy++)
					if (dx || dy)
						Call("draw_text_transformed", { RValue(x + dx * thickness), RValue(y + dy * thickness), RValue(text.c_str()), RValue(scale), RValue(scale), RValue(0.0) });
		}
		Call("draw_set_colour", { RValue(color) });
		Call("draw_text_transformed", { RValue(x), RValue(y), RValue(text.c_str()), RValue(scale), RValue(scale), RValue(0.0) });
		Call("draw_set_halign", { RValue(0.0) });
		Call("draw_set_valign", { RValue(0.0) });
		Call("draw_set_colour", { old_color });
		Call("draw_set_alpha", { old_alpha });
	}

	// Texto pequeno abajo a la izquierda (avisos que no deben tapar el nivel).
	void DrawCornerText(const std::string& text, double scale, double color, double outline)
	{
		const double w = Call("display_get_gui_width", {}).ToDouble();
		const double h = Call("display_get_gui_height", {}).ToDouble();
		const RValue old_color = Call("draw_get_colour", {});
		const RValue old_alpha = Call("draw_get_alpha", {});
		Call("draw_set_halign", { RValue(0.0) }); // fa_left
		Call("draw_set_valign", { RValue(2.0) }); // fa_bottom
		Call("draw_set_alpha", { RValue(1.0) });
		const double x = w * 0.02, y = h * 0.97, t = 2.0;
		Call("draw_set_colour", { RValue(outline) });
		for (int dx = -1; dx <= 1; dx++)
			for (int dy = -1; dy <= 1; dy++)
				if (dx || dy)
					Call("draw_text_transformed", { RValue(x + dx * t), RValue(y + dy * t), RValue(text.c_str()), RValue(scale), RValue(scale), RValue(0.0) });
		Call("draw_set_colour", { RValue(color) });
		Call("draw_text_transformed", { RValue(x), RValue(y), RValue(text.c_str()), RValue(scale), RValue(scale), RValue(0.0) });
		Call("draw_set_halign", { RValue(0.0) });
		Call("draw_set_valign", { RValue(0.0) });
		Call("draw_set_colour", { old_color });
		Call("draw_set_alpha", { old_alpha });
	}

	void MatchDrawGui()
	{
		const ULONGLONG now = GetTickCount64();
		constexpr double WHITE = 16777215.0, YELLOW = 65535.0, RED = 255.0; // BGR
		if (g_Match.Frozen)
		{
			if (g_Match.GoAt)
			{
				const long long left = static_cast<long long>(g_Match.GoAt) - static_cast<long long>(now);
				DrawCenteredText(std::to_string((left + 999) / 1000), 6.0, 0.45, WHITE);
			}
			else
			{
				DrawCenteredText(T(Txt::Waiting), 2.0, 0.45, WHITE);
			}
		}
		else if (now < g_Match.GoShownUntil)
		{
			DrawCenteredText(T(Txt::Go), 7.0, 0.45, YELLOW, RED, 4.0);
		}
		// Aviso de la colision tras la salida: "Colision en 3, 2, 1" y luego "Colision activada!".
		if (!g_Match.Frozen && g_RoomCol.ActiveAt)
		{
			constexpr double BLACK = 0.0;
			if (now < g_RoomCol.ActiveAt)
			{
				const ULONGLONG left = g_RoomCol.ActiveAt - now;
				DrawCornerText(T(Txt::CollisionIn, std::to_string((left + 999) / 1000)), 1.5, WHITE, BLACK);
			}
			else if (now < g_RoomCol.AnnouncedUntil)
			{
				DrawCornerText(T(Txt::CollisionOn), 1.5, YELLOW, BLACK);
			}
		}
		if (now < g_Match.BannerUntil)
		{
			// Mensaje del ganador: grande, amarillo con contorno rojo, con un leve latido.
			const double pulse = 1.0 + 0.05 * std::sin(static_cast<double>(now % 100000) / 140.0);
			DrawCenteredText(g_Match.Banner, 6.5 * pulse, 0.3, YELLOW, RED, 5.0);
		}
	}

	bool IsPlayerStep(const char* name)
	{
		return std::strncmp(name, "gml_Object_obj_mario_Step_", 26) == 0 ||
			std::strncmp(name, "gml_Object_obj_marioU_Step_", 27) == 0;
	}

	void CodeCallback(CodeEvent& ctx)
	{
		CInstance* self = std::get<0>(ctx.Arguments());
		CCode* code = std::get<2>(ctx.Arguments());
		if (!code || !code->GetName())
			return;

		const char* name = code->GetName();
		if (g_Diag.is_open())
			DiagCodeEvent(ctx, self, name);

		const bool player_step0 = std::strcmp(name, "gml_Object_obj_mario_Step_0") == 0 ||
			std::strcmp(name, "gml_Object_obj_marioU_Step_0") == 0;
		if (player_step0)
			g_FrameCounter++; // cuenta tambien los frames sin colision (pausa, 3 s tras YA, etc.)

		// obj_persistent existe en todas las salas: lo usamos como "reloj" de la partida.
		if (std::strcmp(name, "gml_Object_obj_persistent_Step_0") == 0)
		{
			if (!ctx.CalledOriginal()) ctx.Call();
			MatchStep();
			return;
		}
		if (std::strcmp(name, "gml_Object_obj_persistent_Other_4") == 0)
		{
			if (!ctx.CalledOriginal()) ctx.Call();
			OnRoomStart(CurrentRoomName());
			return;
		}
		if (std::strcmp(name, "gml_Object_obj_persistent_Draw_64") == 0)
		{
			if (!ctx.CalledOriginal()) ctx.Call();
			MatchDrawGui();
			return;
		}

		// Meta: el juego crea obj_player_goal_* (smb1, smb3, smw, nsmbu, castillo...).
		if (std::strncmp(name, "gml_Object_obj_player_goal_", 27) == 0 && std::strstr(name, "_Create_0") &&
			!g_Match.ReachedGoal && g_Match.Room == "rm_guardabot_play")
		{
			g_Match.ReachedGoal = true;
			const ULONGLONG t = g_Match.StartedAt ? GetTickCount64() - g_Match.StartedAt : 0;
			Log("META alcanzada (%s) a los %.2f s", name, t / 1000.0);
			if (g_Match.Active && Bridge::Connected())
			{
				Bridge::Send(R"({"type":"goal","ms":)" + Num(static_cast<double>(t)) + "}");
				Log("Meta enviada a la sala.");
			}
			else
			{
				Log("Meta NO enviada (partida activa=%d, launcher=%d)", g_Match.Active ? 1 : 0, Bridge::Connected() ? 1 : 0);
			}
		}

		// Congelados: la presentacion del nivel se puede saltar con el boton de salto
		// (obj_mariostart_m_KeyPress_32). Mientras esperamos la salida, la ignoramos.
		if (g_Match.Frozen && std::strncmp(name, "gml_Object_obj_mariostart", 25) == 0 &&
			(std::strstr(name, "_KeyPress_") || std::strstr(name, "_Keyboard_") || std::strstr(name, "_KeyRelease_")))
		{
			ctx.Override(true);
			return;
		}

		// Congelados o perdedores: el personaje no se mueve.
		if ((g_Match.PlayerLocked || g_Match.Frozen) && self && IsPlayerStep(name))
		{
			ctx.Override(true);
			SetB(self, "hspeed", 0.0);
			SetB(self, "vspeed", 0.0);
			SetB(self, "gravity", 0.0);
			return;
		}

		// Colision: Step del personaje (obj_mario en SMB1/SMB3/SMW, obj_marioU en NSMBU),
		// antes del movimiento automatico.
		if (!player_step0 || !self || !CollisionAllowedNow())
			return;

		if (!ctx.CalledOriginal())
			ctx.Call(); // primero el codigo original del juego
		RunCollision(self);
	}
}

EXPORTED AurieStatus ModuleInitialize(
	IN AurieModule* Module,
	IN const fs::path& ModulePath
)
{
	// mods\aurie\mp_collision.dll -> carpeta del juego
	g_GameDir = ModulePath.parent_path().parent_path().parent_path();
	g_Log.open(g_GameDir / "mp_collision.log", std::ios::out | std::ios::trunc);

	g_Yytk = YYTK::GetInterface();
	if (!g_Yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;

	LoadConfig();
	Log("mp_collision cargado. Enabled=%d StandOnHead=%d HeadBump=%d SidePush=%d Bounce=%.1f",
		g_Cfg.Enabled, g_Cfg.StandOnHead, g_Cfg.HeadBump, g_Cfg.SidePush, g_Cfg.BounceSpeed);

	AurieStatus status = g_Yytk->CreateCallback(
		Module,
		EVENT_OBJECT_CALL,
		reinterpret_cast<PVOID>(CodeCallback),
		0
	);
	if (!AurieSuccess(status))
	{
		Log("No se pudo registrar el callback (%s)", AurieStatusToString(status));
		return status;
	}

	Bridge::Start(static_cast<unsigned short>(g_Cfg.BridgePort));


	if (g_Cfg.Diagnostic)
	{
		g_DiagStart = GetTickCount64();
		g_Diag.open(g_GameDir / "mp_diag.log", std::ios::out | std::ios::trunc);
		g_Yytk->CreateCallback(Module, EVENT_FRAME, reinterpret_cast<PVOID>(FrameCallback), 0);
		Log("Diagnostico activo: mp_diag.log (F9 o Ctrl+Shift+D = volcar sala)");
		Diag("Diagnostico iniciado");
	}
	return AURIE_SUCCESS;
}
