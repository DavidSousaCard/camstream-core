/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#include <camstream/discovery.hpp>
#include <camstream/protocol.hpp>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

namespace camstream {
namespace {

// ---------------------------------------------------------------------
// Parser JSON mínimo, só para o anúncio de descoberta.
//
// O anúncio é um objeto plano com strings e números (ver PROTOCOLO.md).
// Em vez de trazer uma biblioteca JSON inteira para a fase 1, extraímos
// os campos conhecidos procurando por "chave" e lendo o valor seguinte.
// Isto NÃO é um parser JSON geral: não entende objetos aninhados nem
// escapes complexos. Se o protocolo crescer, trocar por uma biblioteca
// livre (ex.: nlohmann/json, MIT) — TODO fase 2/3.
// ---------------------------------------------------------------------

bool jsonString(const std::string &json, const char *key, std::string &out)
{
	const std::string needle = std::string("\"") + key + "\"";
	size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos = json.find('"', pos);
	if (pos == std::string::npos)
		return false;
	const size_t end = json.find('"', pos + 1);
	if (end == std::string::npos)
		return false;
	out = json.substr(pos + 1, end - pos - 1);
	return true;
}

bool jsonInt(const std::string &json, const char *key, long &out)
{
	const std::string needle = std::string("\"") + key + "\"";
	size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos++;
	while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t'))
		pos++;
	if (pos >= json.size() ||
	    (json[pos] != '-' && (json[pos] < '0' || json[pos] > '9')))
		return false;
	out = std::strtol(json.c_str() + pos, nullptr, 10);
	return true;
}

bool parseAnnouncement(const std::string &json, const std::string &fromIp,
		       Device &dev)
{
	std::string service;
	if (!jsonString(json, "service", service) ||
	    service != protocol::kServiceName)
		return false;

	long version = 0;
	if (!jsonInt(json, "v", version) || version != protocol::kVersion)
		return false;

	if (!jsonString(json, "id", dev.id) || dev.id.empty())
		return false;
	if (!jsonString(json, "name", dev.name) || dev.name.empty())
		dev.name = dev.id;

	long value = 0;
	if (jsonInt(json, "linkPort", value))
		dev.linkPort = static_cast<std::uint16_t>(value);
	if (jsonInt(json, "width", value))
		dev.width = static_cast<int>(value);
	if (jsonInt(json, "height", value))
		dev.height = static_cast<int>(value);
	if (jsonInt(json, "fps", value))
		dev.fps = static_cast<int>(value);
	jsonString(json, "codec", dev.codec);

	// O IP confiável é o de origem do pacote UDP, não um campo do JSON
	// (o celular pode não saber o próprio IP na rede local).
	dev.ip = fromIp;
	dev.lastSeen = std::chrono::steady_clock::now();
	return true;
}

void closeSocket(socket_t s)
{
#ifdef _WIN32
	closesocket(s);
#else
	close(s);
#endif
}

} // namespace

Discovery &Discovery::instance()
{
	static Discovery discovery;
	return discovery;
}

Discovery::~Discovery()
{
	stop();
}

void Discovery::setLogger(LogFn logger)
{
	std::lock_guard<std::mutex> lock(mutex_);
	logger_ = std::move(logger);
}

void Discovery::log(const std::string &msg) const
{
	LogFn logger;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		logger = logger_;
	}
	if (logger)
		logger(msg);
}

bool Discovery::start()
{
	if (running_.exchange(true))
		return true; // já estava rodando

#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		running_ = false;
		log("descoberta: WSAStartup falhou");
		return false;
	}
#endif

	thread_ = std::thread(&Discovery::run, this);
	return true;
}

void Discovery::stop()
{
	if (!running_.exchange(false))
		return;

	// Fechar o socket desbloqueia o recvfrom da thread.
	const auto s = static_cast<socket_t>(socket_.exchange(-1));
	if (s != kInvalidSocket)
		closeSocket(s);

	if (thread_.joinable())
		thread_.join();

#ifdef _WIN32
	WSACleanup();
#endif
}

std::vector<Device> Discovery::devices() const
{
	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<Device> alive;
	for (const auto &dev : devices_) {
		const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
					 now - dev.lastSeen)
					 .count();
		if (age <= protocol::kDeviceTimeoutMs)
			alive.push_back(dev);
	}
	// Manuais nao expiram (IP digitado pelo usuario).
	alive.insert(alive.end(), manualDevices_.begin(), manualDevices_.end());
	return alive;
}

void Discovery::addManualDevice(const std::string &ip,
				std::uint16_t linkPort,
				const std::string &name)
{
	Device dev;
	dev.id = "manual:" + ip + ":" + std::to_string(linkPort);
	dev.name = name.empty() ? ("Manual " + ip) : name;
	dev.ip = ip;
	dev.linkPort = linkPort;
	dev.lastSeen = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto &existing : manualDevices_) {
		if (existing.id == dev.id) {
			existing = dev;
			return;
		}
	}
	manualDevices_.push_back(dev);
}

void Discovery::removeManualDevice(const std::string &ip,
				   std::uint16_t linkPort)
{
	const std::string id = "manual:" + ip + ":" + std::to_string(linkPort);
	std::lock_guard<std::mutex> lock(mutex_);
	manualDevices_.erase(
		std::remove_if(manualDevices_.begin(), manualDevices_.end(),
			       [&](const Device &d) { return d.id == id; }),
		manualDevices_.end());
}

bool Discovery::find(const std::string &id, Device &out) const
{
	for (const auto &dev : devices()) {
		if (dev.id == id) {
			out = dev;
			return true;
		}
	}
	return false;
}

void Discovery::run()
{
	socket_t sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (sock == kInvalidSocket) {
		log("descoberta: não foi possível criar socket UDP");
		running_ = false;
		return;
	}
	socket_ = static_cast<std::intptr_t>(sock);

	int reuse = 1;
	setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
		   reinterpret_cast<const char *>(&reuse), sizeof(reuse));

	// Timeout curto no recvfrom para a thread perceber o stop()
	// e para limpar dispositivos expirados periodicamente.
#ifdef _WIN32
	DWORD timeoutMs = 500;
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
		   reinterpret_cast<const char *>(&timeoutMs),
		   sizeof(timeoutMs));
#else
	timeval tv{};
	tv.tv_usec = 500000;
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(protocol::kDiscoveryPort);

	if (bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
		log("descoberta: bind na porta " +
		    std::to_string(protocol::kDiscoveryPort) +
		    " falhou (outro programa usando a porta?)");
		closeSocket(sock);
		socket_ = -1;
		running_ = false;
		return;
	}

	log("descoberta: escutando anúncios UDP na porta " +
	    std::to_string(protocol::kDiscoveryPort));

	char buffer[2048];
	while (running_) {
		sockaddr_in from{};
#ifdef _WIN32
		int fromLen = sizeof(from);
#else
		socklen_t fromLen = sizeof(from);
#endif
		const int received = recvfrom(
			sock, buffer, sizeof(buffer) - 1, 0,
			reinterpret_cast<sockaddr *>(&from), &fromLen);
		if (received <= 0)
			continue; // timeout: volta e checa running_

		buffer[received] = '\0';
		char ipText[INET_ADDRSTRLEN] = {};
		inet_ntop(AF_INET, &from.sin_addr, ipText, sizeof(ipText));

		Device dev;
		if (!parseAnnouncement(buffer, ipText, dev))
			continue;

		bool isNew = true;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			for (auto &existing : devices_) {
				if (existing.id == dev.id) {
					existing = dev;
					isNew = false;
					break;
				}
			}
			if (isNew)
				devices_.push_back(dev);

			// Limpa expirados para a tabela não crescer sem fim.
			const auto now = std::chrono::steady_clock::now();
			devices_.erase(
				std::remove_if(
					devices_.begin(), devices_.end(),
					[&](const Device &d) {
						return std::chrono::duration_cast<
							       std::chrono::milliseconds>(
							       now - d.lastSeen)
							       .count() >
						       protocol::kDeviceTimeoutMs;
					}),
				devices_.end());
		}

		if (isNew)
			log("descoberta: celular encontrado: " + dev.name +
			    " (" + dev.ip + ")");
	}

	closeSocket(sock);
	socket_ = -1;
}

} // namespace camstream
