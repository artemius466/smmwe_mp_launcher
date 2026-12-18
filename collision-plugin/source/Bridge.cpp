// Conexion local con el launcher (127.0.0.1), mensajes JSON de una linea.
// Va en su propio archivo porque winsock2.h debe incluirse antes que windows.h.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <string>
#include <vector>

#include "Bridge.hpp"

#pragma comment(lib, "ws2_32.lib")

namespace
{
	SOCKET g_Socket = INVALID_SOCKET;
	bool g_WsaReady = false;
	bool g_Connecting = false;
	unsigned short g_Port = 0;
	ULONGLONG g_NextAttempt = 0;
	std::string g_Inbox;
	std::string g_Outbox;

	void CloseSocket()
	{
		if (g_Socket != INVALID_SOCKET)
			closesocket(g_Socket);
		g_Socket = INVALID_SOCKET;
		g_Connecting = false;
		g_Inbox.clear();
		g_Outbox.clear();
	}

	void TryConnect()
	{
		const ULONGLONG now = GetTickCount64();
		if (now < g_NextAttempt)
			return;
		g_NextAttempt = now + 2000;

		g_Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (g_Socket == INVALID_SOCKET)
			return;
		u_long non_blocking = 1;
		ioctlsocket(g_Socket, FIONBIO, &non_blocking);
		BOOL no_delay = TRUE;
		setsockopt(g_Socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&no_delay), sizeof(no_delay));

		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_port = htons(g_Port);
		inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
		if (connect(g_Socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR &&
			WSAGetLastError() != WSAEWOULDBLOCK)
		{
			CloseSocket();
			return;
		}
		g_Connecting = true;
	}

	bool FinishConnect()
	{
		fd_set write_set, error_set;
		FD_ZERO(&write_set);
		FD_ZERO(&error_set);
		FD_SET(g_Socket, &write_set);
		FD_SET(g_Socket, &error_set);
		timeval zero{};
		if (select(0, nullptr, &write_set, &error_set, &zero) <= 0)
			return false; // todavia conectando
		if (FD_ISSET(g_Socket, &error_set))
		{
			CloseSocket();
			return false;
		}
		g_Connecting = false;
		return true;
	}
}

namespace Bridge
{
	void Start(unsigned short port)
	{
		g_Port = port;
		if (!g_WsaReady)
		{
			WSADATA data;
			g_WsaReady = WSAStartup(MAKEWORD(2, 2), &data) == 0;
		}
	}

	bool Connected()
	{
		return g_Socket != INVALID_SOCKET && !g_Connecting;
	}

	void Send(const std::string& line)
	{
		if (Connected())
			g_Outbox += line + "\n";
	}

	// Se llama una vez por frame desde el hilo del juego. Nunca bloquea.
	void Poll(std::vector<std::string>& lines, bool& just_connected)
	{
		just_connected = false;
		if (!g_WsaReady || !g_Port)
			return;

		if (g_Socket == INVALID_SOCKET)
			TryConnect();
		if (g_Socket == INVALID_SOCKET)
			return;
		if (g_Connecting)
		{
			if (!FinishConnect())
				return;
			just_connected = true;
		}

		char buffer[16384];
		while (true)
		{
			const int n = recv(g_Socket, buffer, sizeof(buffer), 0);
			if (n > 0)
			{
				g_Inbox.append(buffer, n);
				continue;
			}
			if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
			{
				CloseSocket(); // el launcher se cerro
				return;
			}
			break;
		}

		size_t pos;
		while ((pos = g_Inbox.find('\n')) != std::string::npos)
		{
			std::string line = g_Inbox.substr(0, pos);
			g_Inbox.erase(0, pos + 1);
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			if (!line.empty())
				lines.push_back(std::move(line));
		}

		while (!g_Outbox.empty())
		{
			const int sent = send(g_Socket, g_Outbox.data(), static_cast<int>(g_Outbox.size()), 0);
			if (sent > 0)
			{
				g_Outbox.erase(0, sent);
				continue;
			}
			if (WSAGetLastError() != WSAEWOULDBLOCK)
				CloseSocket();
			break;
		}
	}
}
