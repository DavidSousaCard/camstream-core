/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <cstdint>

namespace camstream {

// Tabela graduada contra bufferbloat/head-of-line blocking (TCP).
// atrasoExtraMs = (chegada - PTS - offset) - minimoRecente, ou
// seja: quanto este frame chegou atrasado alem do melhor caminho
// recente. Funcao pura, testavel isolada; quem chama decide a
// acao. O plugin OBS NAO usa esta tabela (comportamento v1.2.1
// preservado); ela e opt-in do Bridge via LinkConnection::Options.
enum class DelayAction {
	Normal,       // <=150ms: decodifica e exibe
	DecodeLatest, // 150-600ms: decodifica todos (referencias), exibe so o ultimo
	DropToIdr,    // >600ms: descarta ate o proximo IDR + KEYFRAME_REQUEST (max 1/s)
	ReconnectRst, // >2s: fecha com RST, placeholder, reconecta backoff curto
};

inline DelayAction classifyDelay(std::int64_t atrasoExtraMs)
{
	if (atrasoExtraMs <= 150)
		return DelayAction::Normal;
	if (atrasoExtraMs <= 600)
		return DelayAction::DecodeLatest;
	if (atrasoExtraMs <= 2000)
		return DelayAction::DropToIdr;
	return DelayAction::ReconnectRst;
}

} // namespace camstream
