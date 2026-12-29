/*
CamStream Core
Copyright (c) 2026 David

Licensed under the MIT License. See LICENSE in the repository root.
Codigo autoral do projeto CamStream; sem codigo do OBS/libobs.
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace camstream {

// Estimador de offset/skew entre o relogio do celular e o do PC,
// a partir de amostras PING/PONG (4 timestamps):
//   t1 = PC envia PING (relogio PC, us)
//   t2 = celular recebe (relogio celular, us)  [quando o app mandar]
//   t3 = celular envia PONG (relogio celular, us)
//   t4 = PC recebe PONG (relogio PC, us)
// Hoje o app ecoa o pts do PING (t2/t3 desconhecidos): nesse caso
// use addRttSample() com o PTS de midia, que estima offset pelo
// caminho de menor atraso (minimo recente), sem skew confiavel.
// Estrutura inicial da Etapa 1: sem libswresample; o resample
// adaptativo entra no Bridge (Etapa 2) consumindo skewPpm().
class ClockSync {
public:
	struct Sample {
		std::int64_t t1Us = 0; // PC
		std::int64_t t2Us = 0; // celular
		std::int64_t t3Us = 0; // celular
		std::int64_t t4Us = 0; // PC
	};

	void reset()
	{
		samples_.clear();
		offsetUs_ = 0.0;
		skewPpm_ = 0.0;
		valid_ = false;
	}

	// Amostra completa de 4 timestamps. Mantem as de menor RTT
	// (o caminho mais limpo estima melhor o offset) e faz
	// regressao linear offset x tempo p/ o skew.
	void addSample(const Sample &s)
	{
		const std::int64_t rtt = (s.t4Us - s.t1Us) - (s.t3Us - s.t2Us);
		if (rtt < 0)
			return;
		samples_.push_back(s);
		while (samples_.size() > kMaxSamples)
			samples_.pop_front();
		recompute();
	}

	// Fallback sem t2/t3: PTS de midia do celular + chegada no PC.
	// Offset = minimo recente de (chegada - pts); skew fica 0.
	void addArrivalSample(std::int64_t phonePtsUs, std::int64_t pcArrivalUs)
	{
		const double delta = static_cast<double>(pcArrivalUs - phonePtsUs);
		if (!valid_ || delta < offsetUs_)
			offsetUs_ = delta;
		else
			offsetUs_ += (delta - offsetUs_) * 0.001; // deriva lenta
		valid_ = true;
	}

	bool valid() const { return valid_; }
	// pcUs ~= phoneUs + offsetUs (no instante da ultima amostra).
	double offsetUs() const { return offsetUs_; }
	// Quanto o relogio do celular adianta/atrasa, em ppm.
	double skewPpm() const { return skewPpm_; }

	// Converte PTS do celular p/ a linha do tempo do PC.
	std::int64_t toPcUs(std::int64_t phoneUs) const
	{
		return phoneUs + static_cast<std::int64_t>(std::llround(offsetUs_));
	}

private:
	static constexpr std::size_t kMaxSamples = 64;

	void recompute()
	{
		if (samples_.empty())
			return;
		// Filtra pelas amostras com RTT perto do minimo.
		std::int64_t minRtt = INT64_MAX;
		for (const auto &s : samples_)
			minRtt = std::min(minRtt, (s.t4Us - s.t1Us) - (s.t3Us - s.t2Us));
		double sumX = 0, sumY = 0, sumXX = 0, sumXY = 0;
		int n = 0;
		const double x0 = static_cast<double>(samples_.front().t4Us);
		for (const auto &s : samples_) {
			const std::int64_t rtt = (s.t4Us - s.t1Us) - (s.t3Us - s.t2Us);
			if (rtt > minRtt + 2000) // >2ms acima do melhor caminho
				continue;
			// Offset classico NTP: ((t2-t1)+(t3-t4))/2 = celular - PC.
			const double off =
				(static_cast<double>(s.t2Us - s.t1Us) +
				 static_cast<double>(s.t3Us - s.t4Us)) /
				2.0;
			const double x = (static_cast<double>(s.t4Us) - x0) / 1e6; // s
			sumX += x;
			sumY += off;
			sumXX += x * x;
			sumXY += x * off;
			n++;
		}
		if (n == 0)
			return;
		const double meanY = sumY / n;
		// offsetUs_ guarda PC - celular (soma ao PTS do celular).
		offsetUs_ = -meanY;
		valid_ = true;
		if (n >= 4) {
			const double denom = n * sumXX - sumX * sumX;
			if (std::fabs(denom) > 1e-9) {
				const double slopeUsPerSec =
					(n * sumXY - sumX * sumY) / denom;
				// slope = d(celular-PC)/dt; skew do celular em ppm.
				skewPpm_ = slopeUsPerSec; // us/s == ppm
			}
		}
	}

	std::deque<Sample> samples_;
	double offsetUs_ = 0.0;
	double skewPpm_ = 0.0;
	bool valid_ = false;
};

} // namespace camstream
