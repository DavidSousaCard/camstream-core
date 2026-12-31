/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#include <camstream/link-connection.hpp>

#include <algorithm>
#include <chrono>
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
#include <netinet/tcp.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

namespace camstream {
namespace {

std::int64_t nowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

void closeSock(socket_t s)
{
#ifdef _WIN32
	closesocket(s);
#else
	shutdown(s, SHUT_RDWR);
	close(s);
#endif
}

bool wouldBlock()
{
#ifdef _WIN32
	return WSAGetLastError() == WSAETIMEDOUT;
#else
	return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}


// Extrai "transport" do JSON do WELCOME ("usb_adb" | "usb_tether" |
// "lan"), so p/ log. Campo opcional: app antigo nao manda e nada
// muda. Parser minimo no padrao do resto do plugin.
std::string welcomeTransport(const std::vector<std::uint8_t> &payload)
{
	const std::string json(payload.begin(), payload.end());
	const std::string needle = "\"transport\"";
	std::size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return std::string();
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return std::string();
	pos = json.find('"', pos);
	if (pos == std::string::npos)
		return std::string();
	const std::size_t end = json.find('"', pos + 1);
	if (end == std::string::npos)
		return std::string();
	return json.substr(pos + 1, end - pos - 1);
}

} // namespace

LinkConnection::~LinkConnection()
{
	disconnect();
}

void LinkConnection::log(const std::string &msg)
{
	Callbacks cb;
	{
		std::lock_guard<std::mutex> lock(targetMutex_);
		cb = callbacks_;
	}
	if (cb.onLog)
		cb.onLog(msg);
}

void LinkConnection::setTarget(const std::string &ip, std::uint16_t linkPort,
			       const std::string &deviceId,
			       Callbacks callbacks)
{
	setTarget(ip, linkPort, deviceId, std::move(callbacks), Options{});
}

void LinkConnection::setTarget(const std::string &ip, std::uint16_t linkPort,
			       const std::string &deviceId,
			       Callbacks callbacks, Options options)
{
	{
		std::lock_guard<std::mutex> lock(targetMutex_);
		const bool same = hasTarget_ && ip_ == ip &&
				  linkPort_ == linkPort &&
				  deviceId_ == deviceId;
		ip_ = ip;
		linkPort_ = linkPort;
		deviceId_ = deviceId;
		callbacks_ = std::move(callbacks);
		options_ = options;
		hasTarget_ = true;
		if (same && running_)
			return;
	}
	// Alvo mudou: derruba socket atual; a thread reconecta no novo.
	closeSocket();
	if (!running_.exchange(true)) {
		if (thread_.joinable())
			thread_.join(); // thread anterior ja terminou
		thread_ = std::thread(&LinkConnection::run, this);
	}
}

void LinkConnection::disconnect()
{
	hasTarget_ = false;
	running_ = false;
	closeSocket();
	if (thread_.joinable() &&
	    thread_.get_id() != std::this_thread::get_id())
		thread_.join();
	connected_ = false;
}

void LinkConnection::shutdownSocket()
{
	const auto s = static_cast<socket_t>(socket_.load());
	if (s != kInvalidSocket) {
#ifdef _WIN32
		shutdown(s, SD_BOTH);
#else
		shutdown(s, SHUT_RDWR);
#endif
	}
}

void LinkConnection::closeSocket()
{
	const auto s = static_cast<socket_t>(socket_.exchange(-1));
	if (s != kInvalidSocket) {
#ifdef _WIN32
		shutdown(s, SD_BOTH);
#endif
		closeSock(s);
	}
}

bool LinkConnection::sendMessage(protocol::MsgType type, std::uint8_t flags,
				 protocol::CodecId codec, std::uint64_t ptsUs,
				 const std::uint8_t *payload, std::size_t size)
{
	const auto s = static_cast<socket_t>(socket_.load());
	if (s == kInvalidSocket || !connected_)
		return false;
	protocol::Header header;
	header.type = type;
	header.flags = flags;
	header.codec = codec;
	header.ptsUs = ptsUs;
	header.payloadSize = static_cast<std::uint32_t>(size);
	std::array<std::uint8_t, protocol::kHeaderSize> buf{};
	protocol::packHeader(header, buf);

	std::lock_guard<std::mutex> lock(writeMutex_);
	auto sendAll = [&](const std::uint8_t *data, std::size_t len) {
		while (len > 0) {
			// Linux: MSG_NOSIGNAL evita SIGPIPE matar o OBS ao enviar
			// para socket que o celular ja fechou.
#ifdef _WIN32
			constexpr int kSendFlags = 0;
#else
			constexpr int kSendFlags = MSG_NOSIGNAL;
#endif
			const int sent = send(s, reinterpret_cast<const char *>(data),
					      static_cast<int>(len), kSendFlags);
			if (sent <= 0)
				return false;
			data += sent;
			len -= static_cast<std::size_t>(sent);
		}
		return true;
	};
	if (!sendAll(buf.data(), buf.size()) ||
	    (size > 0 && !sendAll(payload, size))) {
		// Socket morto (ex.: app minimizado/fechado): acorda a
		// thread de leitura p/ ela reconectar, em vez de ficar
		// presa num recv de conexao meio-aberta.
		shutdownSocket();
		return false;
	}
	return true;
}

bool LinkConnection::sendTally(protocol::TallyState state)
{
	const std::uint8_t byte = static_cast<std::uint8_t>(state);
	return sendMessage(protocol::MsgType::Tally, protocol::FlagNone,
			   protocol::CodecId::None, 0, &byte, 1);
}

bool LinkConnection::requestKeyframe()
{
	return sendMessage(protocol::MsgType::KeyframeRequest,
			   protocol::FlagNone, protocol::CodecId::None, 0,
			   nullptr, 0);
}

bool LinkConnection::sendConfig(const std::string &json)
{
	if (json.empty() || json.size() > protocol::kMaxControlPayload)
		return false;
	return sendMessage(protocol::MsgType::Config, protocol::FlagNone,
			   protocol::CodecId::None, 0,
			   reinterpret_cast<const std::uint8_t *>(json.data()),
			   json.size());
}

bool LinkConnection::recvExact(std::uint8_t *out, std::size_t size)
{
	const auto s = static_cast<socket_t>(socket_.load());
	if (s == kInvalidSocket)
		return false;
	// PING a cada 1s de verdade, independente do trafego: checado a
	// cada volta do laco de leitura (com video a 30fps, recv retorna
	// o tempo todo) e tambem no timeout de leitura (sem video).
	// Antes so pingava no timeout: com video fluindo nunca pingava,
	// e o soTimeout de leitura do app derrubava a TCP a cada ~5s
	// (loop imagem ~5s / tela roxa ~3s). Escrita de 20 bytes com
	// TCP_NODELAY, serializada pelo writeMutex_: nao bloqueia a
	// leitura nem adiciona latencia ao video.
	auto maybePing = [this]() {
		const std::int64_t now = nowMs();
		if (connected_ && now - lastPingMs_.load() >= 1000) {
			lastPingMs_ = now;
			sendMessage(protocol::MsgType::Ping,
				    protocol::FlagNone,
				    protocol::CodecId::None,
				    static_cast<std::uint64_t>(now) * 1000,
				    nullptr, 0);
		}
	};
	std::size_t got = 0;
	while (got < size) {
		if (!running_)
			return false;
		maybePing();
		const int r = recv(s, reinterpret_cast<char *>(out + got),
				   static_cast<int>(size - got), 0);
		if (r > 0) {
			got += static_cast<std::size_t>(r);
			continue;
		}
		if (r == 0)
			return false;
		if (wouldBlock()) {
			// Timeout de leitura (sem video): mesmo ping de 1s
			// e checagem do pong.
			maybePing();
			// 10s, nao 3s: app minimizado atrasa PONG/frames
			// (Android suspende threads em background). Com 3s,
			// matavamos a TCP + backoff de 1s = ciclo de ~4s
			// imagem/tela roxa. Qualquer mensagem (video
			// incluso) renova lastPongMs_; morte real costuma
			// aparecer como erro de send/recv bem antes.
			Options opt;
			{
				std::lock_guard<std::mutex> lock(targetMutex_);
				opt = options_;
			}
			if (connected_ && opt.noBytesTimeoutMs > 0 &&
			    nowMs() - lastBytesMs_.load() >
				    opt.noBytesTimeoutMs) {
				log("link: sem bytes, reconectando");
				Callbacks cb;
				{
					std::lock_guard<std::mutex> lock(
						targetMutex_);
					cb = callbacks_;
				}
				if (cb.onPlaceholder)
					cb.onPlaceholder();
				return false;
			}
			if (connected_ &&
			    nowMs() - lastPongMs_.load() > opt.pongTimeoutMs) {
				log("link: sem pong, reconectando");
				return false;
			}
			continue;
		}
		return false;
	}
	return true;
}

bool LinkConnection::connectOnce()
{
	std::string ip;
	std::uint16_t port;
	std::string deviceId;
	Callbacks cb;
	Options opt;
	{
		std::lock_guard<std::mutex> lock(targetMutex_);
		ip = ip_;
		port = linkPort_;
		deviceId = deviceId_;
		cb = callbacks_;
		opt = options_;
	}
	if (ip.empty() || port == 0)
		return false;

	socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == kInvalidSocket)
		return false;

	int one = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
		   reinterpret_cast<const char *>(&one), sizeof(one));
	// Buffer de recepcao: plugin usa 1MiB (absorve rajada de IDR);
	// Bridge usa 128-256KiB (buffer grande = latencia escondida).
	int rcvBuf = opt.rcvBufBytes;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF,
		   reinterpret_cast<const char *>(&rcvBuf), sizeof(rcvBuf));
#ifdef _WIN32
	DWORD timeoutMs = 250;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
		   reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO,
		   reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
#else
	timeval tv{};
	tv.tv_usec = 250000;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
		closeSock(s);
		return false;
	}
	// Connect com timeout de 2s (nao-bloqueante + select): sem isso,
	// IP que sumiu (celular minimizado/fora da rede) prende a thread
	// de reconexao por dezenas de segundos no connect() bloqueante.
	{
#ifdef _WIN32
		u_long nonBlocking = 1;
		ioctlsocket(s, FIONBIO, &nonBlocking);
#else
		const int flags = fcntl(s, F_GETFL, 0);
		fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
		bool ok = connect(s, reinterpret_cast<sockaddr *>(&addr),
				  sizeof(addr)) == 0;
		if (!ok) {
#ifdef _WIN32
			const bool inProgress =
				WSAGetLastError() == WSAEWOULDBLOCK;
#else
			const bool inProgress = errno == EINPROGRESS;
#endif
			if (inProgress) {
				fd_set writeSet;
				FD_ZERO(&writeSet);
				FD_SET(s, &writeSet);
				timeval tv{};
				tv.tv_sec = 2;
				if (select(static_cast<int>(s) + 1, nullptr,
					   &writeSet, nullptr, &tv) > 0) {
					int err = 0;
#ifdef _WIN32
					int errLen = sizeof(err);
#else
					socklen_t errLen = sizeof(err);
#endif
					ok = getsockopt(s, SOL_SOCKET, SO_ERROR,
							reinterpret_cast<char *>(&err),
							&errLen) == 0 &&
					     err == 0;
				}
			}
		}
#ifdef _WIN32
		nonBlocking = 0;
		ioctlsocket(s, FIONBIO, &nonBlocking);
#else
		fcntl(s, F_SETFL, flags);
#endif
		if (!ok) {
			closeSock(s);
			return false;
		}
	}
	socket_ = static_cast<std::intptr_t>(s);
	connected_ = true;
	clock_.reset();
	minTransitUs_ = -1;
	droppingToIdr_ = false;
	lastBytesMs_ = nowMs();
	lastPongMs_ = nowMs();
	lastPingMs_ = nowMs(); // primeiro PING 1s apos conectar
	log("link: conectado em " + ip + ":" + std::to_string(port));
	if (cb.onStateChanged)
		cb.onStateChanged(true);

	// HELLO + pedido de keyframe (PROTOCOLO.md secao 3).
	// Defaults = HELLO byte a byte igual ao plugin v1.2.1.
	const std::string hello = protocol::buildHello(opt.hello);
	const bool helloOk = sendMessage(
		protocol::MsgType::Hello, protocol::FlagNone,
		protocol::CodecId::None, 0,
		reinterpret_cast<const std::uint8_t *>(hello.data()),
		hello.size());
	if (helloOk)
		requestKeyframe();

	std::array<std::uint8_t, protocol::kHeaderSize> headerBuf{};
	while (helloOk && running_ && hasTarget_) {
		if (!recvExact(headerBuf.data(), headerBuf.size()))
			break;
		protocol::Header header;
		if (!protocol::unpackHeader(headerBuf, header)) {
			log("link: framing invalido, fechando conexao");
			break;
		}
		// Limites por tipo (PROTOCOLO.md secao 2).
		const std::uint32_t limit =
			protocol::payloadLimit(header.type);
		if (header.payloadSize > limit) {
			log("link: payload acima do limite, fechando");
			break;
		}
		lastPongMs_ = nowMs(); // qualquer msg prova vida (video incluso)
		lastBytesMs_ = nowMs();
		std::vector<std::uint8_t> payload(header.payloadSize);
		if (header.payloadSize > 0 &&
		    !recvExact(payload.data(), payload.size()))
			break;

		switch (header.type) {
		case protocol::MsgType::Welcome: {
			const std::string transport =
				welcomeTransport(payload);
			log(transport.empty()
				    ? "link: WELCOME recebido"
				    : "link: WELCOME recebido (transport=" +
					      transport + ")");
			requestKeyframe();
			break;
		}
		case protocol::MsgType::VideoConfig:
			if (cb.onVideoConfig)
				cb.onVideoConfig(payload, header.ptsUs, header.codec);
			break;
		case protocol::MsgType::VideoFrame: {
			const bool keyframe =
				(header.flags & protocol::FlagKeyframe) != 0;
			if (opt.gradedDelay && header.ptsUs > 0) {
				const std::int64_t arrivalUs = nowMs() * 1000;
				clock_.addArrivalSample(
					static_cast<std::int64_t>(header.ptsUs),
					arrivalUs);
				const std::int64_t transitUs =
					arrivalUs -
					static_cast<std::int64_t>(header.ptsUs);
				if (minTransitUs_ < 0 || transitUs < minTransitUs_)
					minTransitUs_ = transitUs;
				const std::int64_t extraMs =
					(transitUs - minTransitUs_) / 1000;
				const DelayAction action = classifyDelay(extraMs);
				if (action == DelayAction::ReconnectRst) {
					log("link: atraso >2s, reconectando (RST)");
					if (cb.onPlaceholder)
						cb.onPlaceholder();
					goto done;
				}
				if (action == DelayAction::DropToIdr && !keyframe) {
					droppingToIdr_ = true;
					if (nowMs() - lastKeyframeReqMs_ >= 1000) {
						lastKeyframeReqMs_ = nowMs();
						requestKeyframe();
					}
					break; // descarta ate o IDR
				}
				if (droppingToIdr_ && !keyframe)
					break;
				droppingToIdr_ = false;
			}
			if (cb.onVideoFrame)
				cb.onVideoFrame(payload, header.ptsUs, keyframe,
						header.codec);
			break;
		}
		case protocol::MsgType::AudioConfig:
			if (cb.onAudioConfig)
				cb.onAudioConfig(payload, header.ptsUs,
						 header.codec);
			break;
		case protocol::MsgType::AudioFrame:
			if (cb.onAudioFrame)
				cb.onAudioFrame(payload, header.ptsUs,
						header.codec);
			break;
		case protocol::MsgType::Status:
			if (cb.onStatus)
				cb.onStatus(std::string(payload.begin(),
							payload.end()));
			break;
		case protocol::MsgType::Ping:
			sendMessage(protocol::MsgType::Pong, protocol::FlagNone,
				    protocol::CodecId::None, header.ptsUs,
				    nullptr, 0);
			break;
		case protocol::MsgType::Pong:
			lastPongMs_ = nowMs();
			break;
		case protocol::MsgType::Bye: {
			const std::string body(payload.begin(), payload.end());
			if (body.find("invalid_pin") != std::string::npos) {
				log("link: conexao recusada pelo celular (PIN incorreto ou ausente)");
				if (cb.onAuthRejected)
					cb.onAuthRejected("PIN incorreto ou ausente");
			} else {
				log("link: BYE recebido");
			}
			goto done;
		}
		default:
			// Tipos futuros: pula payload (extensao sem quebrar v1).
			break;
		}
	}
done:
	connected_ = false;
	if (opt.rstOnReconnect) {
		// SO_LINGER=0: fecha com RST e esvazia a fila travada
		// no celular na hora (opt-in do Bridge).
		const auto s = static_cast<socket_t>(socket_.load());
		if (s != kInvalidSocket) {
			linger ling{};
			ling.l_onoff = 1;
			ling.l_linger = 0;
			setsockopt(s, SOL_SOCKET, SO_LINGER,
				   reinterpret_cast<const char *>(&ling),
				   sizeof(ling));
		}
	}
	closeSocket();
	if (cb.onStateChanged)
		cb.onStateChanged(false);
	return true;
}

void LinkConnection::run()
{
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	int backoffSec = 1;
	while (running_ && hasTarget_) {
		const bool wasConnected = connectOnce();
		if (!running_ || !hasTarget_)
			break;
		if (wasConnected)
			backoffSec = 1;
		// Espera com backoff (plugin 1/2/5s; Bridge 1/2/3s),
		// acordando se parar.
		int backoffMax = 5;
		{
			std::lock_guard<std::mutex> lock(targetMutex_);
			backoffMax = options_.backoffMaxSec;
		}
		for (int i = 0; i < backoffSec * 10 && running_ && hasTarget_; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		backoffSec = std::min(backoffSec * 2, backoffMax);
		if (backoffMax == 5 && backoffSec == 4)
			backoffSec = 5;
	}
	connected_ = false;
	running_ = false;
#ifdef _WIN32
	WSACleanup();
#endif
}

} // namespace camstream
