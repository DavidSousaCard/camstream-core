/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <camstream/discovery.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace camstream {

// Prefixo do id salvo nas settings da fonte para dispositivos USB.
// Distingue do deviceId estavel anunciado via UDP (LAN), p/ o mesmo
// celular poder existir nas duas listas sem colidir: "usb:<serial>".
inline constexpr const char *kUsbIdPrefix = "usb:";

inline bool isUsbDeviceId(const std::string &id)
{
	return id.rfind(kUsbIdPrefix, 0) == 0;
}

// Parser da resposta de "host:devices" do servidor ADB: linhas
// "<serial>\t<state>" (podem vir campos extras apos o state).
// Retorna apenas seriais USB utilizaveis: state == "device"
// (autorizado), sem ':' (serial de ADB via rede, ex.:
// "192.168.1.5:5555", nao e cabo) e sem prefixo "emulator-".
// Exposto no header p/ teste isolado sem framework.
std::vector<std::string> parseAdbDevicesPayload(const std::string &payload);

// Descoberta de celulares via cabo USB usando o servidor ADB local
// (127.0.0.1:5037), estilo DroidCam: poll a cada ~2s, forward
// tcp:<porta local 47820..47839> -> tcp:47812 no celular, e o
// aparelho entra na MESMA lista da fonte OBS com sufixo [USB].
// A conexao depois e o LinkConnection de sempre, apontado para
// 127.0.0.1:<porta local>: protocolo CSLK identico ao da LAN.
//
// Thread unica/global (singleton, como Discovery), start/stop no
// load/unload do plugin. Nao depende do libobs; log injetado.
class UsbDiscovery {
public:
	using LogFn = std::function<void(const std::string &)>;

	static UsbDiscovery &instance();

	void setLogger(LogFn logger);
	bool start(); // idempotente
	void stop();

	// Dispositivos USB com forward ativo, no mesmo formato Device
	// da descoberta UDP: id "usb:<serial>", ip "127.0.0.1",
	// linkPort = porta local do forward, name com sufixo [USB].
	std::vector<Device> devices() const;
	bool find(const std::string &id, Device &out) const;

	UsbDiscovery(const UsbDiscovery &) = delete;
	UsbDiscovery &operator=(const UsbDiscovery &) = delete;

private:
	struct Entry {
		std::string serial;
		std::uint16_t localPort = 0;
		bool forwardOk = false;
		bool forwardFailLogged = false;
		std::chrono::steady_clock::time_point lastForward{};
	};

	UsbDiscovery() = default;
	~UsbDiscovery();

	void run();
	void pollOnce();
	void maybeStartAdbServer();
	void log(const std::string &msg) const;

	std::atomic<bool> running_{false};
	std::thread thread_;

	mutable std::mutex mutex_;
	std::map<std::string, Entry> entries_; // chave: serial

	mutable std::mutex loggerMutex_;
	LogFn logger_;

	// So tocados na thread de poll.
	int failStreak_ = 0;
	std::chrono::steady_clock::time_point lastAdbStartAttempt_{};
	bool adbMissingLogged_ = false;
};

} // namespace camstream
