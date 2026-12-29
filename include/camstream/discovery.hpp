/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace camstream {

// Um celular que anunciou presença na rede local.
// Preenchido a partir do JSON de descoberta (ver PROTOCOLO.md).
struct Device {
	std::string id;         // id estável do aparelho (não muda entre sessões)
	std::string name;       // nome amigável, ex.: "Galaxy S23 Ultra"
	std::string ip;         // IP de onde o anúncio veio
	std::uint16_t linkPort = 0; // porta TCP da conexão CamStream Link no celular
	std::string codec;      // ex.: "h264"
	int width = 0;
	int height = 0;
	int fps = 0;
	std::chrono::steady_clock::time_point lastSeen{};
};

// Serviço de descoberta: escuta anúncios UDP broadcast dos celulares
// numa thread própria e mantém a tabela de dispositivos vivos.
//
// Não depende do libobs de propósito: pode ser testado/compilado
// isolado. O log é injetado por quem usa (plugin-main passa obs_log).
class Discovery {
public:
	using LogFn = std::function<void(const std::string &)>;

	static Discovery &instance();

	void setLogger(LogFn logger);
	bool start(); // idempotente
	void stop();

	// Cópia da lista de dispositivos vivos (anúncio recente).
	std::vector<Device> devices() const;
	bool find(const std::string &id, Device &out) const;

	// Dispositivo manual por IP:porta (fallback quando o broadcast
	// UDP nao atravessa a rede). Nao expira; id "manual:<ip>:<porta>".
	// Aditivo: o plugin nao usa (comportamento v1.2.1 preservado).
	void addManualDevice(const std::string &ip, std::uint16_t linkPort,
			     const std::string &name = "");
	void removeManualDevice(const std::string &ip, std::uint16_t linkPort);

	Discovery(const Discovery &) = delete;
	Discovery &operator=(const Discovery &) = delete;

private:
	Discovery() = default;
	~Discovery();

	void run();
	void log(const std::string &msg) const;

	std::atomic<bool> running_{false};
	std::thread thread_;
	// Socket guardado como intptr_t para não vazar headers de rede
	// (winsock2.h / sys/socket.h) para quem inclui este header.
	std::atomic<std::intptr_t> socket_{-1};

	mutable std::mutex mutex_;
	std::vector<Device> devices_;
	std::vector<Device> manualDevices_;
	LogFn logger_;
};

} // namespace camstream
