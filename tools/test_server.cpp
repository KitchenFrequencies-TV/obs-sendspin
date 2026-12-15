// Standalone Sendspin server that streams a test tone, for testing clients
// (e.g. LedFx) without OBS. Usage:
//   sendspin-test-server [--port 8927] [--freq 440] [--beat] [--seconds 0] [--key-file path]
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "sendspin/crypto.h"
#include "sendspin/server.h"

static std::atomic<bool> g_stop{false};

static sendspin::Key32 load_or_create_key(const std::string &path)
{
	sendspin::Key32 key{};
	std::ifstream in(path);
	std::string hex;
	sendspin::Bytes b;
	if (in >> hex && sendspin::hex_decode(hex, b) && b.size() == 32) {
		std::copy(b.begin(), b.end(), key.begin());
		return key;
	}
	sendspin::random_bytes(key.data(), key.size());
	std::ofstream(path) << sendspin::hex_encode(key.data(), key.size()) << "\n";
	return key;
}

int main(int argc, char **argv)
{
	sendspin::ServerConfig cfg;
	cfg.name = "Sendspin Test Tone";
	double freq = 440.0, seconds = 0;
	bool beat = false;
	std::string key_file = "sendspin-test-server.key";
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		auto next = [&]() {
			return i + 1 < argc ? std::string(argv[++i]) : std::string();
		};
		if (a == "--port")
			cfg.port = std::stoi(next());
		else if (a == "--freq")
			freq = std::stod(next());
		else if (a == "--seconds")
			seconds = std::stod(next());
		else if (a == "--lead")
			cfg.lead_ms = std::stoi(next());
		else if (a == "--key-file")
			key_file = next();
		else if (a == "--beat")
			beat = true;
		else if (a == "--no-mdns")
			cfg.mdns = false;
		else {
			std::fprintf(stderr, "unknown arg %s\n", a.c_str());
			return 2;
		}
	}
	cfg.private_key = load_or_create_key(key_file);
	cfg.log = [](sendspin::LogLevel, const std::string &m) {
		std::cout << "[sendspin] " << m << std::endl;
	};

	sendspin::Server server(cfg);
	std::string err;
	if (!server.start(err)) {
		std::fprintf(stderr, "failed to start: %s\n", err.c_str());
		return 1;
	}
	std::signal(SIGINT, [](int) { g_stop = true; });
	std::signal(SIGTERM, [](int) { g_stop = true; });

	const int rate = 48000, channels = 2, frames = 1024;
	const double pi = 3.14159265358979323846;
	std::vector<int16_t> buf(frames * channels);
	uint64_t sample = 0;
	auto start = std::chrono::steady_clock::now();
	while (!g_stop) {
		for (int i = 0; i < frames; i++, sample++) {
			double t = (double)sample / rate;
			double amp = 0.5;
			// --beat: 120 BPM kick-like envelope so LED effects visibly pulse.
			if (beat)
				amp = 0.8 * std::exp(-8.0 * std::fmod(t, 0.5));
			int16_t v = (int16_t)(amp * 32767 * std::sin(2 * pi * freq * t));
			buf[i * 2] = buf[i * 2 + 1] = v;
		}
		server.push_audio(buf.data(), frames, channels, rate);
		std::this_thread::sleep_until(start + std::chrono::microseconds(sample * 1000000 / rate));
		if (seconds > 0 && (double)sample / rate >= seconds)
			break;
	}
	server.stop();
	return 0;
}
