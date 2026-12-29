/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#include <camstream/usb-discovery.hpp>
#include <camstream/protocol.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

namespace camstream {
namespace {

constexpr std::uint16_t kAdbServerPort = 5037;
constexpr std::uint16_t kUsbLocalPortFirst = 47820;
constexpr std::uint16_t kUsbLocalPortLast = 47839; // 20 celulares USB
constexpr int kPollIntervalMs = 2000;
constexpr int kForwardRenewSec = 30;
constexpr int kAdbStartRetrySec = 15;
constexpr int kSocketTimeoutMs = 700;

void closeSock(socket_t s)
{
#ifdef _WIN32
	closesocket(s);
#else
	close(s);
#endif
}

bool wouldBlock()
{
#ifdef _WIN32
	const int err = WSAGetLastError();
	return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK;
#else
	return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

void setTimeouts(socket_t s, int timeoutMs)
{
#ifdef _WIN32
	DWORD tv = static_cast<DWORD>(timeoutMs);
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
		   reinterpret_cast<const char *>(&tv), sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO,
		   reinterpret_cast<const char *>(&tv), sizeof(tv));
#else
	timeval tv{};
	tv.tv_sec = timeoutMs / 1000;
	tv.tv_usec = (timeoutMs % 1000) * 1000;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

// Conecta em 127.0.0.1:porta com timeout curto (nao-bloqueante +
// select, mesmo padrao do LinkConnection). kInvalidSocket se falhar
// — ex.: servidor ADB ainda nao iniciado.
socket_t connectLocal(std::uint16_t port, int timeoutMs)
{
	socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == kInvalidSocket)
		return kInvalidSocket;
	setTimeouts(s, timeoutMs);

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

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
		const bool inProgress = WSAGetLastError() == WSAEWOULDBLOCK;
#else
		const bool inProgress = errno == EINPROGRESS;
#endif
		if (inProgress) {
			fd_set writeSet;
			FD_ZERO(&writeSet);
			FD_SET(s, &writeSet);
			timeval tv{};
			tv.tv_sec = timeoutMs / 1000;
			tv.tv_usec = (timeoutMs % 1000) * 1000;
			if (select(static_cast<int>(s) + 1, nullptr, &writeSet,
				   nullptr, &tv) > 0) {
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
		return kInvalidSocket;
	}
	return s;
}

bool sendAll(socket_t s, const std::string &data)
{
	std::size_t sent = 0;
	while (sent < data.size()) {
#ifdef _WIN32
		constexpr int kSendFlags = 0;
#else
		constexpr int kSendFlags = MSG_NOSIGNAL; // sem SIGPIPE no OBS
#endif
		const int r = send(s, data.data() + sent,
				   static_cast<int>(data.size() - sent),
				   kSendFlags);
		if (r <= 0)
			return false;
		sent += static_cast<std::size_t>(r);
	}
	return true;
}

bool recvExact(socket_t s, char *out, std::size_t size)
{
	std::size_t got = 0;
	while (got < size) {
		const int r = recv(s, out + got,
				   static_cast<int>(size - got), 0);
		if (r > 0) {
			got += static_cast<std::size_t>(r);
			continue;
		}
		if (r == 0 || !wouldBlock())
			return false;
		// Timeout do SO_RCVTIMEO: desiste (poll tenta de novo).
		return false;
	}
	return true;
}

// Le "<4-hex-len><payload>" do protocolo ADB. Payload limitado a
// 64 KiB: host:devices com dezenas de aparelhos cabe folgado.
bool recvAdbPayload(socket_t s, std::string &out)
{
	char lenBuf[5] = {};
	if (!recvExact(s, lenBuf, 4))
		return false;
	const long len = std::strtol(lenBuf, nullptr, 16);
	if (len < 0 || len > 64 * 1024)
		return false;
	out.assign(static_cast<std::size_t>(len), '\0');
	return len == 0 || recvExact(s, out.data(), out.size());
}

// Uma requisicao ao servidor ADB local: envia "<4-hex-len><query>",
// le OKAY/FAIL. Com payloadExpected, le tambem o payload seguinte
// (host:devices). Sem payload (forward/killforward), algumas
// versoes do servidor mandam um segundo OKAY: leitura opcional
// curta, resultado ignorado. Nunca bloqueia alem dos timeouts.
bool adbRequest(const std::string &query, bool payloadExpected,
		std::string *payloadOut, std::string *errorOut)
{
	socket_t s = connectLocal(kAdbServerPort, kSocketTimeoutMs);
	if (s == kInvalidSocket) {
		if (errorOut)
			*errorOut = "servidor ADB nao respondeu em 127.0.0.1:5037";
		return false;
	}
	char header[8];
	std::snprintf(header, sizeof(header), "%04x",
		      static_cast<unsigned>(query.size()));
	bool ok = sendAll(s, std::string(header) + query);
	char status[5] = {};
	ok = ok && recvExact(s, status, 4);
	if (!ok) {
		if (errorOut)
			*errorOut = "falha de comunicacao com o servidor ADB";
		closeSock(s);
		return false;
	}
	if (std::strncmp(status, "FAIL", 4) == 0) {
		std::string msg;
		recvAdbPayload(s, msg);
		if (errorOut)
			*errorOut = msg.empty() ? "FAIL do servidor ADB" : msg;
		closeSock(s);
		return false;
	}
	if (std::strncmp(status, "OKAY", 4) != 0) {
		if (errorOut)
			*errorOut = "resposta inesperada do servidor ADB";
		closeSock(s);
		return false;
	}
	if (payloadExpected) {
		std::string payload;
		ok = recvAdbPayload(s, payload);
		if (ok && payloadOut)
			*payloadOut = std::move(payload);
	} else {
		setTimeouts(s, 150);
		char extra[4];
		recv(s, extra, sizeof(extra), 0); // segundo OKAY opcional
	}
	closeSock(s);
	return ok;
}

bool serialUsable(const std::string &serial)
{
	if (serial.empty() || serial.size() > 64)
		return false;
	// ':' = ADB via rede (nao e cabo) e quebraria a query
	// host-serial:<serial>:...; ';' idem. Emulador nao e USB.
	if (serial.find_first_of(":; \t\r\n") != std::string::npos)
		return false;
	if (serial.rfind("emulator-", 0) == 0)
		return false;
	return true;
}

// Porta local inicial deterministica por serial (FNV-1a): o mesmo
// celular tende a cair na mesma porta entre sessoes do OBS, o que
// mantem o alvo salvo estavel. Colisao entre seriais resolve
// andando na faixa ate achar porta livre (ver pollOnce).
std::uint16_t preferredPort(const std::string &serial)
{
	std::uint32_t hash = 2166136261u;
	for (unsigned char c : serial) {
		hash ^= c;
		hash *= 16777619u;
	}
	const std::uint32_t span =
		static_cast<std::uint32_t>(kUsbLocalPortLast - kUsbLocalPortFirst + 1);
	return static_cast<std::uint16_t>(kUsbLocalPortFirst + (hash % span));
}

bool fileExecutable(const std::string &path)
{
#ifdef _WIN32
	const DWORD attrs = GetFileAttributesA(path.c_str());
	return attrs != INVALID_FILE_ATTRIBUTES &&
	       (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
	return access(path.c_str(), X_OK) == 0;
#endif
}

std::string envVar(const char *name)
{
#ifdef _WIN32
	char buf[1024];
	const DWORD len = GetEnvironmentVariableA(name, buf, sizeof(buf));
	return (len > 0 && len < sizeof(buf)) ? std::string(buf, len)
					      : std::string();
#else
	const char *value = std::getenv(name);
	return value ? value : "";
#endif
}

// Diretorio do proprio plugin (adb empacotado ao lado da .dll/.so).
std::string ownModuleDir()
{
#ifdef _WIN32
	static const int anchor = 0; // endereco dentro desta DLL
	HMODULE module = nullptr;
	if (!GetModuleHandleExA(
		    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
			    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		    reinterpret_cast<LPCSTR>(&anchor), &module))
		return std::string();
	char path[MAX_PATH];
	const DWORD len = GetModuleFileNameA(module, path, sizeof(path));
	if (len == 0 || len >= sizeof(path))
		return std::string();
	std::string full(path, len);
	const std::size_t slash = full.find_last_of("\\/");
	return slash == std::string::npos ? std::string()
					  : full.substr(0, slash);
#else
	// Sem dladdr (evita -ldl): diretorio do executavel do OBS.
	char path[4096];
	const ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
	if (len <= 0)
		return std::string();
	path[len] = '\0';
	std::string full(path);
	const std::size_t slash = full.find_last_of('/');
	return slash == std::string::npos ? std::string()
					  : full.substr(0, slash);
#endif
}

std::string findAdbExecutable()
{
#ifdef _WIN32
	constexpr const char *kExe = "adb.exe";
	constexpr char kSep = ';';
	constexpr char kSlash = '\\';
#else
	constexpr const char *kExe = "adb";
	constexpr char kSep = ':';
	constexpr char kSlash = '/';
#endif
	std::vector<std::string> candidates;

	// 1) Ao lado do plugin (empacotado) e em platform-tools/ vizinho.
	const std::string ownDir = ownModuleDir();
	if (!ownDir.empty()) {
		candidates.push_back(ownDir + kSlash + kExe);
		candidates.push_back(ownDir + kSlash + "platform-tools" +
				     kSlash + kExe);
	}
	// 2) SDK do Android Studio (variaveis e caminho padrao).
	for (const char *var : {"ANDROID_HOME", "ANDROID_SDK_ROOT"}) {
		const std::string root = envVar(var);
		if (!root.empty())
			candidates.push_back(root + kSlash + "platform-tools" +
					     kSlash + kExe);
	}
#ifdef _WIN32
	const std::string localAppData = envVar("LOCALAPPDATA");
	if (!localAppData.empty())
		candidates.push_back(localAppData +
				     "\\Android\\Sdk\\platform-tools\\adb.exe");
#else
	const std::string home = envVar("HOME");
	if (!home.empty())
		candidates.push_back(home + "/Android/Sdk/platform-tools/adb");
	candidates.push_back("/usr/bin/adb");
	candidates.push_back("/usr/local/bin/adb");
#endif
	// 3) PATH.
	const std::string path = envVar("PATH");
	std::size_t start = 0;
	while (start <= path.size()) {
		const std::size_t end = path.find(kSep, start);
		const std::string dir = path.substr(
			start, end == std::string::npos ? std::string::npos
							: end - start);
		if (!dir.empty())
			candidates.push_back(dir + kSlash + kExe);
		if (end == std::string::npos)
			break;
		start = end + 1;
	}

	for (const auto &candidate : candidates) {
		if (fileExecutable(candidate))
			return candidate;
	}
	return std::string();
}

// "adb start-server" silencioso, sem janela de console e sem
// esperar: o cliente adb sobe o daemon e sai sozinho.
bool spawnAdbStartServer(const std::string &adbPath)
{
#ifdef _WIN32
	std::string command = "\"" + adbPath + "\" start-server";
	STARTUPINFOA si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (!CreateProcessA(nullptr, command.data(), nullptr, nullptr,
			    FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
			    &pi))
		return false;
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
#else
	// Fork duplo: neto vira o cliente adb (orfao adotado pelo init,
	// sem zumbi no processo do OBS); filho sai na hora e e colhido.
	const pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
		const pid_t grandchild = fork();
		if (grandchild != 0)
			_exit(grandchild > 0 ? 0 : 1);
		setsid();
		const int devNull = open("/dev/null", O_RDWR);
		if (devNull >= 0) {
			dup2(devNull, STDIN_FILENO);
			dup2(devNull, STDOUT_FILENO);
			dup2(devNull, STDERR_FILENO);
			if (devNull > STDERR_FILENO)
				close(devNull);
		}
		execl(adbPath.c_str(), adbPath.c_str(), "start-server",
		      static_cast<char *>(nullptr));
		_exit(127);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

} // namespace

std::vector<std::string> parseAdbDevicesPayload(const std::string &payload)
{
	std::vector<std::string> serials;
	std::size_t start = 0;
	while (start < payload.size()) {
		const std::size_t eol = payload.find('\n', start);
		std::string line = payload.substr(
			start, eol == std::string::npos ? std::string::npos
							: eol - start);
		start = eol == std::string::npos ? payload.size() : eol + 1;
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const std::size_t tab = line.find('\t');
		if (tab == std::string::npos)
			continue;
		const std::string serial = line.substr(0, tab);
		// State e a primeira palavra apos o tab; versoes novas do
		// ADB podem anexar campos (device product:... model:...).
		std::string state = line.substr(tab + 1);
		const std::size_t space = state.find_first_of(" \t");
		if (space != std::string::npos)
			state = state.substr(0, space);
		if (state != "device" || !serialUsable(serial))
			continue;
		if (std::find(serials.begin(), serials.end(), serial) ==
		    serials.end())
			serials.push_back(serial);
	}
	return serials;
}

UsbDiscovery &UsbDiscovery::instance()
{
	static UsbDiscovery discovery;
	return discovery;
}

UsbDiscovery::~UsbDiscovery()
{
	stop();
}

void UsbDiscovery::setLogger(LogFn logger)
{
	std::lock_guard<std::mutex> lock(loggerMutex_);
	logger_ = std::move(logger);
}

void UsbDiscovery::log(const std::string &msg) const
{
	LogFn logger;
	{
		std::lock_guard<std::mutex> lock(loggerMutex_);
		logger = logger_;
	}
	if (logger)
		logger(msg);
}

bool UsbDiscovery::start()
{
	if (running_.exchange(true))
		return true; // ja estava rodando
#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		running_ = false;
		log("usb: WSAStartup falhou");
		return false;
	}
#endif
	thread_ = std::thread(&UsbDiscovery::run, this);
	return true;
}

void UsbDiscovery::stop()
{
	if (!running_.exchange(false))
		return;
	if (thread_.joinable())
		thread_.join();
#ifdef _WIN32
	WSACleanup();
#endif
	// Forwards ficam no servidor ADB de proposito: sao do adb, nao
	// do OBS, e reaproveitar na proxima abertura acelera a volta.
	// Cabo desconectado e quem remove (pollOnce/killforward).
}

std::vector<Device> UsbDiscovery::devices() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<Device> alive;
	for (const auto &[serial, entry] : entries_) {
		if (!entry.forwardOk)
			continue; // sem tunel, nao promete o aparelho
		Device dev;
		dev.id = std::string(kUsbIdPrefix) + serial;
		// Sem probe HELLO de proposito: conectar no servidor do
		// app so p/ ler o nome derrubaria a conexao real da fonte
		// (cliente unico). Nome amigavel vem do STATUS/telemetria
		// apos conectar; na lista, serial identifica o aparelho.
		dev.name = "Android USB (" + serial + ") [USB]";
		dev.ip = "127.0.0.1";
		dev.linkPort = entry.localPort;
		dev.codec = "h264";
		dev.lastSeen = std::chrono::steady_clock::now();
		alive.push_back(dev);
	}
	return alive;
}

bool UsbDiscovery::find(const std::string &id, Device &out) const
{
	for (const auto &dev : devices()) {
		if (dev.id == id) {
			out = dev;
			return true;
		}
	}
	return false;
}

void UsbDiscovery::maybeStartAdbServer()
{
	const auto now = std::chrono::steady_clock::now();
	if (std::chrono::duration_cast<std::chrono::seconds>(
		    now - lastAdbStartAttempt_)
		    .count() < kAdbStartRetrySec)
		return;
	lastAdbStartAttempt_ = now;

	const std::string adbPath = findAdbExecutable();
	if (adbPath.empty()) {
		if (!adbMissingLogged_) {
			adbMissingLogged_ = true;
			log("usb: servidor ADB nao responde e adb nao foi "
			    "encontrado (PATH/SDK/ao lado do plugin); "
			    "USB direto indisponivel, LAN segue normal");
		}
		return;
	}
	if (spawnAdbStartServer(adbPath))
		log("usb: iniciando servidor ADB (" + adbPath + ")");
	else
		log("usb: falha ao iniciar servidor ADB (" + adbPath + ")");
}

void UsbDiscovery::pollOnce()
{
	std::string payload;
	std::string error;
	if (!adbRequest("host:devices", true, &payload, &error)) {
		maybeStartAdbServer();
		// Falha transitoria nao apaga a lista; servidor morto por
		// ~3 polls (6s) = forwards nao existem mais, limpa.
		if (++failStreak_ >= 3) {
			std::lock_guard<std::mutex> lock(mutex_);
			if (!entries_.empty()) {
				entries_.clear();
				log("usb: servidor ADB sumiu; lista USB limpa");
			}
		}
		return;
	}
	failStreak_ = 0;
	const std::vector<std::string> serials =
		parseAdbDevicesPayload(payload);
	const auto now = std::chrono::steady_clock::now();

	std::vector<Entry> removed;
	std::vector<Entry> needForward;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		// Cabo desconectado (ou autorizacao revogada): sai da lista.
		for (auto it = entries_.begin(); it != entries_.end();) {
			if (std::find(serials.begin(), serials.end(),
				      it->first) == serials.end()) {
				removed.push_back(it->second);
				it = entries_.erase(it);
			} else {
				++it;
			}
		}
		for (const auto &serial : serials) {
			auto it = entries_.find(serial);
			if (it == entries_.end()) {
				// Aloca porta: preferida pelo hash, andando
				// na faixa ate achar livre entre os atuais.
				std::uint16_t port = preferredPort(serial);
				for (int tries = 0;
				     tries <= kUsbLocalPortLast -
						      kUsbLocalPortFirst;
				     tries++) {
					bool taken = false;
					for (const auto &[other, entry] :
					     entries_) {
						(void)other;
						if (entry.localPort == port) {
							taken = true;
							break;
						}
					}
					if (!taken)
						break;
					port = port >= kUsbLocalPortLast
						       ? kUsbLocalPortFirst
						       : static_cast<std::uint16_t>(
								 port + 1);
				}
				Entry entry;
				entry.serial = serial;
				entry.localPort = port;
				it = entries_.emplace(serial, entry).first;
			}
			Entry &entry = it->second;
			const bool renewDue =
				std::chrono::duration_cast<std::chrono::seconds>(
					now - entry.lastForward)
					.count() >= kForwardRenewSec;
			if (!entry.forwardOk || renewDue)
				needForward.push_back(entry);
		}
	}

	// Rede fora do mutex: killforward/forward podem levar ~1s.
	for (const auto &entry : removed) {
		std::string ignored;
		adbRequest("host-serial:" + entry.serial +
				   ":killforward:tcp:" +
				   std::to_string(entry.localPort),
			   false, nullptr, &ignored);
		log("usb: celular desconectado do cabo: " + entry.serial);
	}
	for (const auto &entry : needForward) {
		std::string fwdError;
		const bool ok = adbRequest(
			"host-serial:" + entry.serial + ":forward:tcp:" +
				std::to_string(entry.localPort) + ";tcp:" +
				std::to_string(protocol::kLinkPort),
			false, nullptr, &fwdError);
		bool logOk = false;
		bool logFail = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = entries_.find(entry.serial);
			if (it == entries_.end() ||
			    it->second.localPort != entry.localPort)
				continue; // desconectou no meio do caminho
			logOk = ok && !it->second.forwardOk;
			logFail = !ok && !it->second.forwardFailLogged;
			it->second.forwardOk = ok;
			it->second.forwardFailLogged = !ok;
			it->second.lastForward = now;
		}
		if (logOk)
			log("usb: celular no cabo: " + entry.serial +
			    " [USB] em 127.0.0.1:" +
			    std::to_string(entry.localPort) + " -> celular:" +
			    std::to_string(protocol::kLinkPort));
		else if (logFail)
			log("usb: forward falhou p/ " + entry.serial + " (" +
			    fwdError + ")");
	}
}

void UsbDiscovery::run()
{
	log("usb: descoberta via cabo (ADB local) ativa");
	while (running_) {
		pollOnce();
		// Espera interruptivel: stop() nao fica preso no poll.
		for (int waited = 0; waited < kPollIntervalMs && running_;
		     waited += 100)
			std::this_thread::sleep_for(
				std::chrono::milliseconds(100));
	}
}

} // namespace camstream
