// Minimal Sendspin server: accepts player clients (e.g. LedFx), runs the Noise
// handshake with the Sentinel PSK (unpaired access) and streams PCM audio.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "sendspin/crypto.h"

namespace ix {
class WebSocketServer;
class WebSocket;
} // namespace ix

namespace sendspin {

class MdnsAdvertiser;
struct Client;

enum class LogLevel { Debug, Info, Warning, Error };

struct ServerConfig {
	int port = 8927;
	std::string host = "0.0.0.0";
	std::string name = "OBS";
	std::string path = "/sendspin";
	Key32 private_key{}; // X25519 static key; persist it so clients see a stable server_id
	int lead_ms = 300;   // how far in the future audio is scheduled
	bool mdns = true;
	std::function<void(LogLevel, const std::string &)> log;
};

struct ClientInfo {
	std::string name;
	std::string address;
	bool streaming = false;
	std::string format; // e.g. "pcm 48000 Hz 1 ch"
};

// Microseconds on the server's monotonic clock (the clock clients sync to).
int64_t now_us();

class Server {
public:
	explicit Server(ServerConfig cfg);
	~Server();

	bool start(std::string &err);
	void stop();

	// Interleaved signed 16-bit PCM. Call from the audio thread; blocks only on socket writes.
	void push_audio(const int16_t *pcm, size_t frames, int channels, int sample_rate);

	size_t client_count();
	std::vector<ClientInfo> clients();
	std::string server_id() const { return server_id_; }

private:
	void handle_cleartext(Client &c, const std::string &text);
	void handle_json(Client &c, const std::string &text, int64_t received_us);
	void start_stream_if_ready(Client &c, int channels, int sample_rate);
	void log(LogLevel lvl, const std::string &msg);
	void reap_dead();

	ServerConfig cfg_;
	std::string server_id_;
	std::string group_id_;
	std::unique_ptr<ix::WebSocketServer> ws_;
	std::unique_ptr<MdnsAdvertiser> mdns_;

	std::mutex clients_mu_;
	std::map<std::string, std::shared_ptr<Client>> clients_;

	// Audio timeline (only touched from the audio thread).
	int64_t next_ts_ = 0;
	int last_rate_ = 0;
};

} // namespace sendspin
