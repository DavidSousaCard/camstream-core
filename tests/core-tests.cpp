/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Testes executaveis sem framework: retorna != 0 na primeira falha.
*/

#include <camstream/clock.hpp>
#include <camstream/delay-policy.hpp>
#include <camstream/discovery.hpp>
#include <camstream/protocol.hpp>
#include <camstream/status.hpp>
#include <camstream/usb-discovery.hpp>

#include <cmath>
#include <cstdio>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                            \
	do {                                                                   \
		if (!(cond)) {                                                 \
			std::printf("FALHA %s:%d: %s\n", __FILE__, __LINE__,   \
				    #cond);                                    \
			failures++;                                            \
		}                                                              \
	} while (0)

using namespace camstream;

int main()
{
	// Framing round-trip.
	protocol::Header in;
	in.type = protocol::MsgType::VideoFrame;
	in.flags = protocol::FlagKeyframe;
	in.codec = protocol::CodecId::H265;
	in.ptsUs = 1234567890123ULL;
	in.payloadSize = 4096;
	std::array<std::uint8_t, protocol::kHeaderSize> buf{};
	protocol::packHeader(in, buf);
	protocol::Header out;
	CHECK(protocol::unpackHeader(buf, out));
	CHECK(out.type == in.type && out.flags == in.flags &&
	      out.codec == in.codec && out.ptsUs == in.ptsUs &&
	      out.payloadSize == in.payloadSize);

	// Magic/version/limite invalidos fecham a conexao.
	auto bad = buf;
	bad[0] = 'X';
	CHECK(!protocol::unpackHeader(bad, out));
	bad = buf;
	bad[4] = 99;
	CHECK(!protocol::unpackHeader(bad, out));
	protocol::Header big = in;
	big.payloadSize = protocol::kMaxPayload + 1;
	protocol::packHeader(big, buf);
	CHECK(!protocol::unpackHeader(buf, out));

	// Limites por tipo.
	CHECK(protocol::payloadLimit(protocol::MsgType::VideoFrame) ==
	      protocol::kMaxVideoPayload);
	CHECK(protocol::payloadLimit(protocol::MsgType::AudioFrame) ==
	      protocol::kMaxAudioPayload);
	CHECK(protocol::payloadLimit(protocol::MsgType::Config) ==
	      protocol::kMaxControlPayload);
	CHECK(protocol::payloadLimit(protocol::MsgType::Status) ==
	      protocol::kMaxControlPayload);

	// HELLO default byte a byte igual ao plugin v1.2.1.
	const std::string hello = protocol::buildHello(protocol::HelloCaps{});
	CHECK(hello ==
	      "{\"type\":\"hello\",\"v\":1,\"plugin\":\"camstream-link\","
	      "\"want\":{\"codec\":\"h264\",\"codecs\":[\"h264\",\"h265\"],"
	      "\"audio\":\"opus\",\"status\":true,\"remote\":true,"
	      "\"ping\":true}}");
	// HELLO estendido (Bridge): campos aditivos.
	protocol::HelloCaps caps;
	caps.client = "camstream-bridge";
	caps.maxWidth = 1920;
	caps.maxHeight = 1080;
	caps.streamEpoch = 7;
	const std::string hello2 = protocol::buildHello(caps);
	CHECK(hello2.find("\"plugin\":\"camstream-bridge\"") !=
	      std::string::npos);
	CHECK(hello2.find("\"max_width\":1920") != std::string::npos);
	CHECK(hello2.find("\"stream_epoch\":7") != std::string::npos);

	// Parser STATUS completo (app v3.0.0) e antigo (sem campos novos).
	PhoneStatus st;
	CHECK(parsePhoneStatus(
		"{\"cameraName\":\"CAM 1\",\"batteryPct\":84,"
		"\"charging\":true,\"batteryTempTenthsC\":362,"
		"\"thermalStatus\":0,\"lens\":\"1x\",\"streaming\":true,"
		"\"remoteEnabled\":true,\"blackout\":true,"
		"\"isoRecording\":false}",
		st));
	CHECK(st.cameraName == "CAM 1" && st.batteryPct == 84 && st.charging);
	CHECK(st.batteryTempTenthsC == 362 && st.blackout && !st.isoRecording);
	PhoneStatus old;
	CHECK(parsePhoneStatus("{\"batteryPct\":50}", old));
	CHECK(old.batteryPct == 50 && !old.blackout && !old.isoRecording);
	PhoneStatus junk;
	CHECK(!parsePhoneStatus("lixo", junk));

	// JSONs CONFIG exatos (whitelist do app).
	CHECK(cmdSetLens("front") == "{\"cmd\":\"set_lens\",\"lens\":\"front\"}");
	CHECK(cmdFocus() == "{\"cmd\":\"focus\"}");
	CHECK(cmdExposureStep(-1) == "{\"cmd\":\"exposure_step\",\"delta\":-1}");
	CHECK(cmdWbStep(1) == "{\"cmd\":\"wb_step\",\"delta\":1}");
	CHECK(cmdStartStream() == "{\"cmd\":\"start_stream\"}");
	CHECK(cmdStopStream() == "{\"cmd\":\"stop_stream\"}");
	CHECK(cmdSetBlackout(true) == "{\"cmd\":\"set_blackout\",\"enabled\":true}");
	CHECK(cmdSetIsoRecord(false) ==
	      "{\"cmd\":\"set_iso_record\",\"enabled\":false}");

	// Tabela graduada de atraso.
	CHECK(classifyDelay(0) == DelayAction::Normal);
	CHECK(classifyDelay(150) == DelayAction::Normal);
	CHECK(classifyDelay(151) == DelayAction::DecodeLatest);
	CHECK(classifyDelay(600) == DelayAction::DecodeLatest);
	CHECK(classifyDelay(601) == DelayAction::DropToIdr);
	CHECK(classifyDelay(2000) == DelayAction::DropToIdr);
	CHECK(classifyDelay(2001) == DelayAction::ReconnectRst);

	// Clock: celular adiantado 5s e andando +100ppm.
	ClockSync clock;
	for (int i = 0; i < 20; i++) {
		const std::int64_t t1 = 1000000LL * i; // PC, 1s entre amostras
		const double phoneAt = 5000000.0 + t1 * 1.0001; // +5s, +100ppm
		ClockSync::Sample s;
		s.t1Us = t1;
		s.t2Us = static_cast<std::int64_t>(phoneAt + 2000); // ida 2ms
		s.t3Us = s.t2Us + 500;
		s.t4Us = t1 + 4500; // volta 2ms
		clock.addSample(s);
	}
	CHECK(clock.valid());
	// offset PC-celular ~= -5s (tolerancia pelo skew acumulado).
	CHECK(std::fabs(clock.offsetUs() + 5000000.0) < 5000.0);
	CHECK(std::fabs(clock.skewPpm() - 100.0) < 20.0);

	// Clock fallback por chegada (minimo recente).
	ClockSync arrival;
	arrival.addArrivalSample(1000000, 1150000);
	arrival.addArrivalSample(2000000, 2200000);
	CHECK(arrival.valid());
	CHECK(std::fabs(arrival.offsetUs() - 150000.0) < 100.0); // minimo recente + deriva lenta

	// Parser ADB: so autorizados USB de verdade.
	const auto serials = parseAdbDevicesPayload(
		"RQCX906E52N\tdevice\n"
		"ABC123\tunauthorized\n"
		"192.168.1.5:5555\tdevice\n"
		"emulator-5554\tdevice\n");
	CHECK(serials.size() == 1 && serials[0] == "RQCX906E52N");
	CHECK(isUsbDeviceId("usb:RQCX906E52N"));
	CHECK(!isUsbDeviceId("c05aeff7-04d5"));

	// Dispositivo manual nao expira e aparece na lista.
	Discovery &disc = Discovery::instance();
	disc.addManualDevice("192.168.1.50", 47812, "Manual teste");
	Device found;
	CHECK(disc.find("manual:192.168.1.50:47812", found));
	CHECK(found.ip == "192.168.1.50" && found.linkPort == 47812);
	disc.removeManualDevice("192.168.1.50", 47812);
	CHECK(!disc.find("manual:192.168.1.50:47812", found));

	if (failures == 0)
		std::printf("TODOS OS TESTES PASSARAM\n");
	return failures == 0 ? 0 : 1;
}
