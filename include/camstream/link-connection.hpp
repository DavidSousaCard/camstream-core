/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <camstream/clock.hpp>
#include <camstream/delay-policy.hpp>
#include <camstream/protocol.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace camstream {

// Conexao TCP unica plugin -> celular (fase 2/3), PROTOCOLO.md secoes 2-5,9.
// Thread propria gerencia conectar/reconectar/ler; toda escrita passa por
// um mutex (escritora unica serializada: frames nunca se intercalam).
// Nenhum callback bloqueia thread do OBS alem de copias curtas.
class LinkConnection {
public:
	struct Callbacks {
		std::function<void(const std::vector<std::uint8_t> &, std::uint64_t ptsUs, protocol::CodecId codec)> onVideoConfig;
		std::function<void(const std::vector<std::uint8_t> &, std::uint64_t ptsUs, bool keyframe, protocol::CodecId codec)> onVideoFrame;
		std::function<void(const std::vector<std::uint8_t> &, std::uint64_t ptsUs, protocol::CodecId codec)> onAudioConfig;
		std::function<void(const std::vector<std::uint8_t> &, std::uint64_t ptsUs, protocol::CodecId codec)> onAudioFrame;
		std::function<void(bool connected)> onStateChanged;
		std::function<void(const std::string &)> onStatus;
		std::function<void(const std::string &)> onLog;
		// Opt-in (Bridge): sinal caiu/atrasou demais; exiba
		// placeholder. Nunca chamado com as opcoes padrao.
		std::function<void()> onPlaceholder;
		// Opt-in: celular recusou conexao por PIN LAN incorreto/ausente.
		std::function<void(const std::string &reason)> onAuthRejected;
	};

	// Opcoes de sessao. Os DEFAULTS reproduzem byte a byte o
	// comportamento do plugin v1.2.1 (HELLO identico, SO_RCVBUF
	// 1MiB, morte so por 10s sem pong, backoff 1/2/5s). O Bridge
	// liga a politica nova: rcvBufBytes 128-256KiB,
	// noBytesTimeoutMs 2000, backoff 1/2/3s, gradedDelay true.
	struct Options {
		protocol::HelloCaps hello;
		int rcvBufBytes = 1024 * 1024;
		int noBytesTimeoutMs = 0; // 0 = desligado (plugin)
		int pongTimeoutMs = 10000;
		int backoffMaxSec = 5;
		bool gradedDelay = false; // tabela delay-policy.hpp
		bool rstOnReconnect = false; // SO_LINGER=0 ao derrubar
	};

	~LinkConnection();

	// Define o alvo e sobe a thread de sessao (reconecta com backoff
	// 1/2/5s enquanto o alvo estiver definido). Idempotente p/ mesmo alvo.
	void setTarget(const std::string &ip, std::uint16_t linkPort,
		       const std::string &deviceId, Callbacks callbacks);
	void setTarget(const std::string &ip, std::uint16_t linkPort,
		       const std::string &deviceId, Callbacks callbacks,
		       Options options);
	void disconnect(); // para thread e fecha socket
	bool connected() const { return connected_.load(); }
	bool hasTarget() const { return hasTarget_.load(); }

	bool sendTally(protocol::TallyState state);
	bool requestKeyframe();
	bool sendConfig(const std::string &json);

private:
	void run();
	bool connectOnce();
	void closeSocket();
	void shutdownSocket();
	bool sendMessage(protocol::MsgType type, std::uint8_t flags,
			 protocol::CodecId codec, std::uint64_t ptsUs,
			 const std::uint8_t *payload, std::size_t size);
	bool recvExact(std::uint8_t *out, std::size_t size);
	void log(const std::string &msg);

	std::atomic<bool> running_{false};
	std::atomic<bool> connected_{false};
	std::atomic<bool> hasTarget_{false};
	std::thread thread_;
	std::mutex writeMutex_;
	std::mutex targetMutex_;
	std::string ip_;
	std::uint16_t linkPort_ = 0;
	std::string deviceId_;
	Callbacks callbacks_;
	std::atomic<std::intptr_t> socket_{-1};
	std::atomic<std::int64_t> lastPongMs_{0};
	std::atomic<std::int64_t> lastPingMs_{0};
	std::atomic<std::int64_t> lastBytesMs_{0};
	Options options_; // protegido por targetMutex_
	ClockSync clock_; // so na thread de leitura
	std::int64_t minTransitUs_ = -1; // idem
	std::int64_t lastKeyframeReqMs_ = 0; // idem
	bool droppingToIdr_ = false; // idem
};

} // namespace camstream
