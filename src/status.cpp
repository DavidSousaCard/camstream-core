/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#include <camstream/status.hpp>

#include <cstdlib>

namespace camstream {
namespace {

// Parsers minimos p/ JSON plano do STATUS (mesmo padrao do
// discovery: sem dependencia nova). Campos ausentes mantem o
// valor anterior; app antigo simplesmente nao manda os campos.
bool statusJsonInt(const std::string &json, const char *key, int &out)
{
	const std::string needle = std::string("\"") + key + "\"";
	std::size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	const char *begin = json.c_str() + pos + 1;
	char *end = nullptr;
	const long value = std::strtol(begin, &end, 10);
	if (end == begin)
		return false;
	out = static_cast<int>(value);
	return true;
}

bool statusJsonBool(const std::string &json, const char *key, bool &out)
{
	const std::string needle = std::string("\"") + key + "\"";
	std::size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos++;
	while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t'))
		pos++;
	if (json.compare(pos, 4, "true") == 0) {
		out = true;
		return true;
	}
	if (json.compare(pos, 5, "false") == 0) {
		out = false;
		return true;
	}
	return false;
}

bool statusJsonString(const std::string &json, const char *key,
		      std::string &out)
{
	const std::string needle = std::string("\"") + key + "\"";
	std::size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos = json.find('"', pos);
	if (pos == std::string::npos)
		return false;
	std::string value;
	for (std::size_t i = pos + 1; i < json.size(); i++) {
		if (json[i] == '\\' && i + 1 < json.size()) {
			// Escape simples: mantem o caractere escapado.
			// \uXXXX (acentos em cameraName) nao e decodificado:
			// o app manda UTF-8 cru, como no anuncio UDP.
			value += json[++i];
		} else if (json[i] == '"') {
			out = value;
			return true;
		} else {
			value += json[i];
		}
	}
	return false;
}

} // namespace

bool parsePhoneStatus(const std::string &json, PhoneStatus &status)
{
	bool any = false;
	int value = 0;
	bool flag = false;
	std::string text;
	if (statusJsonString(json, "cameraName", text) && !text.empty()) {
		status.cameraName = text;
		any = true;
	}
	if (statusJsonInt(json, "batteryPct", value)) {
		status.batteryPct = value;
		any = true;
	}
	if (statusJsonBool(json, "charging", flag)) {
		status.charging = flag;
		any = true;
	}
	if (statusJsonInt(json, "batteryTempTenthsC", value)) {
		status.batteryTempTenthsC = value;
		any = true;
	}
	if (statusJsonInt(json, "thermalStatus", value)) {
		status.thermalStatus = value;
		any = true;
	}
	if (statusJsonString(json, "lens", text) && !text.empty()) {
		status.lens = text;
		any = true;
	}
	if (statusJsonBool(json, "streaming", flag)) {
		status.streaming = flag;
		any = true;
	}
	if (statusJsonBool(json, "remoteEnabled", flag)) {
		status.remoteEnabled = flag;
		any = true;
	}
	// Campos do app v3.0.0: ausentes em versoes anteriores,
	// o fallback false ja esta no struct.
	if (statusJsonBool(json, "blackout", flag)) {
		status.blackout = flag;
		any = true;
	}
	if (statusJsonBool(json, "isoRecording", flag)) {
		status.isoRecording = flag;
		any = true;
	}
	if (any)
		status.hasStatus = true;
	return any;
}

} // namespace camstream
