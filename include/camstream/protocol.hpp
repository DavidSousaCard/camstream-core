/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// Constantes e framing do protocolo CamStream Link v1.
// Especificação completa em PROTOCOLO.md — manter os dois em sincronia.
namespace camstream::protocol {

// Versão do protocolo (campo "v" da descoberta e byte version do framing).
inline constexpr std::uint8_t kVersion = 1;

// Porta UDP (broadcast) onde o PLUGIN escuta os anúncios dos celulares.
// O celular envia para 255.255.255.255:kDiscoveryPort a cada 1 segundo.
inline constexpr std::uint16_t kDiscoveryPort = 47810;

// Porta TCP onde o CELULAR escuta a conexão CamStream Link.
// O plugin conecta nela; vídeo, áudio, tally e controle trafegam
// todos nessa única conexão (TCP com TCP_NODELAY nos dois lados).
inline constexpr std::uint16_t kLinkPort = 47812;

// Intervalo de anúncio do celular e tempo para considerar o
// dispositivo "sumido" (sem anúncio) e removê-lo da lista.
inline constexpr int kAnnounceIntervalMs = 1000;
inline constexpr int kDeviceTimeoutMs = 5000;

// Valor do campo "service" no anúncio de descoberta.
inline constexpr const char *kServiceName = "camstream-link";

// ---------------------------------------------------------------------
// Framing binário da conexão TCP (fase 2/3).
//
// Cabeçalho fixo de 20 bytes, todos os inteiros em LITTLE-ENDIAN:
//   magic        4 bytes  "CSLK"
//   version      1 byte   kVersion
//   msg_type     1 byte   MsgType
//   flags        1 byte   Flags (bits abaixo; reservados = 0)
//   codec_id     1 byte   CodecId
//   pts_us       8 bytes  uint64 LE, presentationTimeUs do celular
//   payload_size 4 bytes  uint32 LE, tamanho do payload seguinte
//   payload      payload_size bytes
// ---------------------------------------------------------------------

inline constexpr std::array<char, 4> kMagic = {'C', 'S', 'L', 'K'};
inline constexpr std::size_t kHeaderSize = 20;

// Limites de payload (proteção: acima disso, fecha a conexão).
inline constexpr std::uint32_t kMaxVideoPayload = 4u * 1024 * 1024;
inline constexpr std::uint32_t kMaxAudioPayload = 256u * 1024;
inline constexpr std::uint32_t kMaxControlPayload = 64u * 1024;
inline constexpr std::uint32_t kMaxPayload = 8u * 1024 * 1024;

enum class MsgType : std::uint8_t {
	Hello = 0x01,           // plugin -> celular, payload JSON
	Welcome = 0x02,         // celular -> plugin, payload JSON
	VideoConfig = 0x10,     // SPS/PPS (H.264) em Annex-B
	VideoFrame = 0x11,      // NAL units Annex-B de um frame
	AudioConfig = 0x20,     // config do áudio, payload JSON (PROTOCOLO.md)
	AudioFrame = 0x21,      // Opus (principal), AAC ou PCM16, conforme codec_id
	Tally = 0x30,           // plugin -> celular, payload de 1 byte
	KeyframeRequest = 0x31, // plugin -> celular, payload vazio
	Config = 0x32,          // plugin -> celular, payload JSON (controle remoto)
	Status = 0x33,          // celular -> plugin, payload JSON (telemetria)
	Ping = 0x40,            // payload vazio, pts_us = relógio de quem envia
	Pong = 0x41,            // ecoa o pts_us do ping
	Bye = 0x7F,             // encerramento limpo, payload vazio
};

enum class CodecId : std::uint8_t {
	None = 0x00,
	H264 = 0x01,
	H265 = 0x02,  // opcional (nunca padrao; aviso no app)
	Aac = 0x03,   // fallback
	Pcm16 = 0x04, // fallback (interleaved LE; 48kHz estéreo = 1.5 Mbps)
	Opus = 0x05,  // principal: app já produz Opus 128kbps 48kHz estéreo
};

enum Flags : std::uint8_t {
	FlagNone = 0x00,
	FlagKeyframe = 0x01,    // frame é IDR (BUFFER_FLAG_KEY_FRAME)
	FlagCodecConfig = 0x02, // payload é config (SPS/PPS), não frame
	// bits 0x04..0x80 reservados: enviar 0, ignorar ao receber
};

// Tally devolvido ao celular na mesma conexão TCP.
enum class TallyState : std::uint8_t {
	Standby = 0,
	Preview = 1,
	Program = 2,
};

struct Header {
	MsgType type = MsgType::Ping;
	std::uint8_t flags = FlagNone;
	CodecId codec = CodecId::None;
	std::uint64_t ptsUs = 0;
	std::uint32_t payloadSize = 0;
};

inline void writeU32LE(std::uint8_t *out, std::uint32_t value)
{
	out[0] = static_cast<std::uint8_t>(value);
	out[1] = static_cast<std::uint8_t>(value >> 8);
	out[2] = static_cast<std::uint8_t>(value >> 16);
	out[3] = static_cast<std::uint8_t>(value >> 24);
}

inline void writeU64LE(std::uint8_t *out, std::uint64_t value)
{
	for (int i = 0; i < 8; i++)
		out[i] = static_cast<std::uint8_t>(value >> (8 * i));
}

inline std::uint32_t readU32LE(const std::uint8_t *in)
{
	return static_cast<std::uint32_t>(in[0]) |
	       (static_cast<std::uint32_t>(in[1]) << 8) |
	       (static_cast<std::uint32_t>(in[2]) << 16) |
	       (static_cast<std::uint32_t>(in[3]) << 24);
}

inline std::uint64_t readU64LE(const std::uint8_t *in)
{
	std::uint64_t value = 0;
	for (int i = 7; i >= 0; i--)
		value = (value << 8) | in[i];
	return value;
}

// Serializa o cabeçalho em out[0..kHeaderSize).
inline void packHeader(const Header &header,
		       std::array<std::uint8_t, kHeaderSize> &out)
{
	std::memcpy(out.data(), kMagic.data(), kMagic.size());
	out[4] = kVersion;
	out[5] = static_cast<std::uint8_t>(header.type);
	out[6] = header.flags;
	out[7] = static_cast<std::uint8_t>(header.codec);
	writeU64LE(out.data() + 8, header.ptsUs);
	writeU32LE(out.data() + 16, header.payloadSize);
}

// Valida magic/version/limite e preenche `header`.
// Retorna false se a conexão deve ser fechada (magic ou version
// inválidos, ou payload_size acima do limite absoluto).
inline bool unpackHeader(const std::array<std::uint8_t, kHeaderSize> &in,
			 Header &header)
{
	if (std::memcmp(in.data(), kMagic.data(), kMagic.size()) != 0)
		return false;
	if (in[4] != kVersion)
		return false;
	header.type = static_cast<MsgType>(in[5]);
	header.flags = in[6];
	header.codec = static_cast<CodecId>(in[7]);
	header.ptsUs = readU64LE(in.data() + 8);
	header.payloadSize = readU32LE(in.data() + 16);
	return header.payloadSize <= kMaxPayload;
}


// Limite de payload por tipo (acima disso, fecha a conexao).
inline std::uint32_t payloadLimit(MsgType type)
{
	if (type == MsgType::VideoFrame || type == MsgType::VideoConfig)
		return kMaxVideoPayload;
	if (type == MsgType::AudioFrame || type == MsgType::AudioConfig)
		return kMaxAudioPayload;
	return kMaxControlPayload;
}

// Capacidades anunciadas no HELLO (PC -> celular). Campos novos sao
// ADITIVOS: apps antigos ignoram chaves desconhecidas do JSON.
struct HelloCaps {
	std::string client = "camstream-link"; // "camstream-bridge" no Bridge
	bool h264 = true;
	bool h265 = true;
	bool opus = true;
	bool status = true; // quer MSG_STATUS 0x33
	bool remote = true; // pode enviar MSG_CONFIG 0x32
	bool ping = true;   // responde PING com PONG
	int maxWidth = 0;   // 0 = sem limite declarado (nao envia o campo)
	int maxHeight = 0;
	std::uint64_t streamEpoch = 0; // 0 = nao envia (compat. total)
	std::string pin;               // vazio = nao envia (compat. total)
};

// JSON do HELLO. Com os defaults, o resultado e BYTE A BYTE o HELLO
// que o plugin v1.2.1 ja envia (zero mudanca no fio). maxWidth/
// maxHeight/streamEpoch so entram quando > 0 (opt-in do Bridge).
inline std::string buildHello(const HelloCaps &caps)
{
	std::string codecs;
	if (caps.h264)
		codecs += "\"h264\"";
	if (caps.h265) {
		if (!codecs.empty())
			codecs += ",";
		codecs += "\"h265\"";
	}
	std::string json = "{\"type\":\"hello\",\"v\":1,\"plugin\":\"" +
			   caps.client + "\",\"want\":{\"codec\":\"h264\"";
	if (!codecs.empty())
		json += ",\"codecs\":[" + codecs + "]";
	if (caps.opus)
		json += ",\"audio\":\"opus\"";
	if (caps.status)
		json += ",\"status\":true";
	if (caps.remote)
		json += ",\"remote\":true";
	if (caps.ping)
		json += ",\"ping\":true";
	if (caps.maxWidth > 0 && caps.maxHeight > 0) {
		json += ",\"max_width\":" + std::to_string(caps.maxWidth);
		json += ",\"max_height\":" + std::to_string(caps.maxHeight);
	}
	if (caps.streamEpoch > 0)
		json += ",\"stream_epoch\":" +
			std::to_string(caps.streamEpoch);
	json += "}";
	if (!caps.pin.empty()) {
		std::string cleanPin;
		cleanPin.reserve(caps.pin.size());
		for (char c : caps.pin) {
			if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
			    (c >= 'A' && c <= 'Z') || c == '-')
				cleanPin.push_back(c);
		}
		if (!cleanPin.empty())
			json += ",\"pin\":\"" + cleanPin + "\"";
	}
	json += "}";
	return json;
}

} // namespace camstream::protocol
