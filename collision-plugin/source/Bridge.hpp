#pragma once
#include <string>
#include <vector>

// Conexion local plugin <-> launcher. Todo se usa desde el hilo del juego.
namespace Bridge
{
	void Start(unsigned short port);
	bool Connected();
	void Send(const std::string& line);
	void Poll(std::vector<std::string>& lines, bool& just_connected);
}
