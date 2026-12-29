/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <string>

namespace camstream {

// Telemetria STATUS 0x33 ja parseada (celular -> plugin, ~2s).
// Valores -1/-9999 = campo ainda nao recebido (app antigo nao
// manda STATUS, ou manda sem os campos novos blackout/
// isoRecording do app v3.0.0: ausente = false, retrocompativel).
struct PhoneStatus {
	std::string cameraName;
	int batteryPct = -1;
	bool charging = false;
	int batteryTempTenthsC = -9999;
	int thermalStatus = -1;
	std::string lens;
	bool streaming = false;
	bool remoteEnabled = false;
	bool blackout = false;
	bool isoRecording = false;
	bool hasStatus = false;
};

// Mescla um JSON plano de STATUS sobre `status` (campos ausentes
// mantem o valor anterior). Retorna true se algo foi reconhecido.
// Sem dependencia de libobs/Qt: testavel isolado.
bool parsePhoneStatus(const std::string &json, PhoneStatus &status);

// JSONs exatos de comando CONFIG 0x32 (whitelist estrita no app:
// tipos int/boolean, sem espacos). Centralizados aqui p/ dock e
// botoes das propriedades nao divergirem.
inline std::string cmdSetLens(const char *lens)
{
	return std::string("{\"cmd\":\"set_lens\",\"lens\":\"") + lens +
	       "\"}";
}
inline std::string cmdFocus()
{
	return "{\"cmd\":\"focus\"}";
}
inline std::string cmdExposureStep(int delta)
{
	return std::string("{\"cmd\":\"exposure_step\",\"delta\":") +
	       (delta < 0 ? "-1" : "1") + "}";
}
inline std::string cmdWbStep(int delta)
{
	return std::string("{\"cmd\":\"wb_step\",\"delta\":") +
	       (delta < 0 ? "-1" : "1") + "}";
}
inline std::string cmdStartStream()
{
	return "{\"cmd\":\"start_stream\"}";
}
inline std::string cmdStopStream()
{
	return "{\"cmd\":\"stop_stream\"}";
}
inline std::string cmdSetBlackout(bool enabled)
{
	return std::string("{\"cmd\":\"set_blackout\",\"enabled\":") +
	       (enabled ? "true" : "false") + "}";
}
inline std::string cmdSetIsoRecord(bool enabled)
{
	return std::string("{\"cmd\":\"set_iso_record\",\"enabled\":") +
	       (enabled ? "true" : "false") + "}";
}

} // namespace camstream
