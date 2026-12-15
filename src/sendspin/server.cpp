#include "sendspin/server.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <thread>
#include <vector>

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <nlohmann/json.hpp>

#include "sendspin/mdns.h"
#include "sendspin/noise.h"

using json = nlohmann::json;

namespace sendspin {

namespace {

const char SUITE_CHACHAPOLY[] = "25519_ChaChaPoly_SHA256";
constexpr size_t MAX_PLAINTEXT = 65535 - 16;
constexpr uint8_t MSG_JSON = 0;
constexpr uint8_t MSG_PLAYER_AUDIO = 4;
constexpr size_t MAX_QUEUED_BYTES = 256 * 1024; // ~2.7 s of 48 kHz mono s16; audio is dropped beyond this
constexpr int PING_INTERVAL_S = 10;

Key32 sentinel_psk()
{
	const char label[] = "sendspin-sentinel-psk-v1";
	return sha256((const uint8_t *)label, sizeof(label) - 1);
}

std::string psk_id_for(const Key32 &psk)
{
	std::string buf = "sendspin-psk-id-v1";
	buf.append((const char *)psk.data(), psk.size());
	Key32 id = sha256((const uint8_t *)buf.data(), buf.size());
	return b64url_encode(id.data(), id.size());
}

std::string message(const char *type, const json &payload)
{
	return json{{"type", type}, {"payload", payload}}.dump();
}

void put_be(uint8_t *p, uint64_t v, int bytes)
{
	for (int i = 0; i < bytes; i++)
		p[i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
}

// Untrusted JSON accessors that never throw.
std::string str_field(const json &j, const char *key, const std::string &def = "")
{
	auto it = j.find(key);
	return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}
int64_t int_field(const json &j, const char *key, int64_t def = 0)
{
	auto it = j.find(key);
	return it != j.end() && it->is_number_integer() ? it->get<int64_t>() : def;
}
const json &obj_field(const json &j, const char *key)
{
	static const json empty = json::object();
	auto it = j.find(key);
	return it != j.end() && it->is_object() ? *it : empty;
}

} // namespace

int64_t now_us()
{
	using namespace std::chrono;
	return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Format {
	std::string codec;
	int channels = 0, sample_rate = 0, bit_depth = 0;
};

// One connected client. Socket writes happen on a dedicated sender thread so that
// neither the OBS audio thread nor IX callbacks ever block on (or re-enter from) a send.
struct Client {
	enum Phase { WaitInit, WaitHandshake, WaitHello, Active } phase = WaitInit;
	std::mutex mu;                     // protects protocol state and Noise nonces (not held while sending)
	std::shared_ptr<ix::WebSocket> ws; // kept alive for the sender thread
	std::atomic<bool> dead{false};
	std::string name = "?";
	std::string address;
	std::unique_ptr<NoiseInitiator> noise;

	bool legacy_header = false; // aiosendspin <= 9.x: 9-byte audio header (no send_ahead)
	bool player = false;
	bool available = false;
	bool have_player_state = false;
	int delay_ms = 0, min_buffer_ms = 0;
	std::vector<Format> formats;

	bool streaming = false;
	int out_channels = 0, out_rate = 0;
	bool unsupported_logged = false;
	bool drop_logged = false;

	std::mutex qmu;
	std::condition_variable qcv;
	std::deque<std::pair<bool, std::string>> q; // (is_text, frame)
	size_t qbytes = 0;
	std::thread sender;

	explicit Client(std::shared_ptr<ix::WebSocket> w) : ws(std::move(w))
	{
		sender = std::thread([this] { run_sender(); });
	}
	~Client()
	{
		mark_dead();
		if (sender.joinable())
			sender.join();
	}

	void mark_dead()
	{
		{
			std::lock_guard<std::mutex> lk(qmu);
			dead = true;
		}
		qcv.notify_all();
	}

	void run_sender()
	{
		for (;;) {
			std::pair<bool, std::string> item;
			{
				std::unique_lock<std::mutex> lk(qmu);
				qcv.wait(lk, [&] { return dead || !q.empty(); });
				if (dead)
					return;
				item = std::move(q.front());
				q.pop_front();
				qbytes -= item.second.size();
			}
			qcv.notify_all(); // wake drain waiters
			// A failed send may fire the Close callback on this thread; it only marks us dead.
			if (item.first)
				ws->sendText(item.second);
			else
				ws->sendBinary(item.second);
		}
	}

	size_t queued()
	{
		std::lock_guard<std::mutex> lk(qmu);
		return qbytes;
	}

	void enqueue(bool text, std::string frame)
	{
		{
			std::lock_guard<std::mutex> lk(qmu);
			if (dead)
				return;
			qbytes += frame.size();
			q.emplace_back(text, std::move(frame));
		}
		qcv.notify_all();
	}

	// Wait (bounded) until the queue has been written out.
	void drain(std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lk(qmu);
		qcv.wait_for(lk, timeout, [&] { return dead || q.empty(); });
	}

	void send_text(const std::string &text) { enqueue(true, text); }

	// Caller holds mu (Noise nonces must be assigned in queue order).
	bool send_plain(const uint8_t *data, size_t len)
	{
		if (dead || !noise || len > MAX_PLAINTEXT)
			return false;
		Bytes ct = noise->encrypt(data, len);
		enqueue(false, std::string((const char *)ct.data(), ct.size()));
		return true;
	}
	bool send_json(const std::string &text)
	{
		std::string pt(1, (char)MSG_JSON);
		pt += text;
		return send_plain((const uint8_t *)pt.data(), pt.size());
	}
	void close()
	{
		if (ws)
			ws->close();
	}
};

Server::Server(ServerConfig cfg) : cfg_(std::move(cfg))
{
	Key32 pub = x25519_public(cfg_.private_key);
	server_id_ = b64url_encode(pub.data(), pub.size());
	uint8_t gid[32];
	random_bytes(gid, sizeof gid);
	group_id_ = b64url_encode(gid, sizeof gid);
}

Server::~Server()
{
	stop();
}

void Server::log(LogLevel lvl, const std::string &msg)
{
	if (cfg_.log)
		cfg_.log(lvl, msg);
}

void Server::reap_dead()
{
	std::vector<std::shared_ptr<Client>> dead;
	{
		std::lock_guard<std::mutex> lk(clients_mu_);
		for (auto it = clients_.begin(); it != clients_.end();) {
			if (it->second->dead) {
				dead.push_back(std::move(it->second));
				it = clients_.erase(it);
			} else {
				++it;
			}
		}
	}
	// Destructors join sender threads outside the lock.
}

bool Server::start(std::string &err)
{
	if (cfg_.port <= 0 || cfg_.port > 65535) {
		err = "invalid port " + std::to_string(cfg_.port);
		return false;
	}
	ix::initNetSystem();
	ws_ = std::make_unique<ix::WebSocketServer>(cfg_.port, cfg_.host, ix::SocketServer::kDefaultTcpBacklog,
						    ix::SocketServer::kDefaultMaxConnections,
						    ix::WebSocketServer::kDefaultHandShakeTimeoutSecs,
						    ix::SocketServer::kDefaultAddressFamily, PING_INTERVAL_S);
	ws_->disablePerMessageDeflate();
	ws_->setOnClientMessageCallback([this](std::shared_ptr<ix::ConnectionState> state, ix::WebSocket &ws,
					       const ix::WebSocketMessagePtr &msg) {
		int64_t received = now_us();
		const std::string &id = state->getId();
		std::shared_ptr<Client> c;
		if (msg->type == ix::WebSocketMessageType::Close) {
			// May run on the client's own sender thread (send failure): take no reference,
			// so its destructor (which joins that thread) can never run here.
			{
				std::lock_guard<std::mutex> lk(clients_mu_);
				auto it = clients_.find(id);
				if (it != clients_.end())
					it->second->mark_dead();
			}
			log(LogLevel::Info,
			    "client " + state->getRemoteIp() + " disconnected: " + msg->closeInfo.reason);
			return;
		}
		if (msg->type == ix::WebSocketMessageType::Open) {
			reap_dead();
			std::shared_ptr<ix::WebSocket> owned;
			for (auto &w : ws_->getClients())
				if (w.get() == &ws)
					owned = w;
			if (!owned)
				return;
			c = std::make_shared<Client>(owned);
			c->address = state->getRemoteIp();
			std::lock_guard<std::mutex> lk(clients_mu_);
			clients_[id] = c;
		} else {
			std::lock_guard<std::mutex> lk(clients_mu_);
			auto it = clients_.find(id);
			if (it == clients_.end())
				return;
			c = it->second;
		}
		std::lock_guard<std::mutex> lk(c->mu);
		try {
			switch (msg->type) {
			case ix::WebSocketMessageType::Open:
				log(LogLevel::Info,
				    "client connected from " + state->getRemoteIp() + " (" + msg->openInfo.uri + ")");
				break;
			case ix::WebSocketMessageType::Error:
				log(LogLevel::Warning, "websocket error: " + msg->errorInfo.reason);
				break;
			case ix::WebSocketMessageType::Message:
				if (c->phase == Client::Active || c->phase == Client::WaitHello) {
					if (!msg->binary) {
						log(LogLevel::Warning, "cleartext frame after handshake; closing");
						c->close();
						break;
					}
					Bytes pt;
					if (!c->noise->decrypt((const uint8_t *)msg->str.data(), msg->str.size(), pt) ||
					    pt.empty()) {
						log(LogLevel::Warning, "noise decrypt failed; closing");
						c->close();
						break;
					}
					if (pt[0] == MSG_JSON)
						handle_json(*c, std::string(pt.begin() + 1, pt.end()), received);
					// Binary client messages (e.g. source audio) are not used here.
				} else if (!msg->binary) {
					handle_cleartext(*c, msg->str);
				}
				break;
			default:
				break;
			}
		} catch (const std::exception &e) {
			// Untrusted input must never take OBS down.
			log(LogLevel::Warning, std::string("dropping client after error: ") + e.what());
			c->close();
		}
	});
	auto res = ws_->listen();
	if (!res.first) {
		err = res.second;
		ws_.reset();
		return false;
	}
	ws_->start();
	log(LogLevel::Info, "listening on ws://" + cfg_.host + ":" + std::to_string(cfg_.port) + cfg_.path +
				    " (server_id " + server_id_ + ")");
	if (cfg_.mdns) {
		mdns_ = std::make_unique<MdnsAdvertiser>();
		if (!mdns_->start(cfg_.port, cfg_.name, cfg_.path))
			log(LogLevel::Info,
			    "mDNS advertisement unavailable; add the server URL manually in the client");
	}
	return true;
}

void Server::stop()
{
	mdns_.reset();
	if (ws_) {
		std::vector<std::shared_ptr<Client>> snapshot;
		{
			std::lock_guard<std::mutex> lk(clients_mu_);
			for (auto &kv : clients_)
				snapshot.push_back(kv.second);
		}
		for (auto &c : snapshot) {
			std::lock_guard<std::mutex> lk(c->mu);
			if (c->phase == Client::Active) {
				c->send_json(message("stream/end", json::object()));
				c->send_json(message("server/goodbye", {{"reason", "shutdown"}}));
			}
		}
		for (auto &c : snapshot)
			c->drain(std::chrono::milliseconds(200));
		ws_->stop(); // closes sockets and joins connection threads (fires Close -> dead)
		ws_.reset();
	}
	std::map<std::string, std::shared_ptr<Client>> gone;
	{
		std::lock_guard<std::mutex> lk(clients_mu_);
		gone.swap(clients_);
	}
	// Client destructors join sender threads here.
}

size_t Server::client_count()
{
	std::lock_guard<std::mutex> lk(clients_mu_);
	size_t n = 0;
	for (auto &kv : clients_)
		if (kv.second->streaming && !kv.second->dead)
			n++;
	return n;
}

std::vector<ClientInfo> Server::clients()
{
	std::vector<std::shared_ptr<Client>> snapshot;
	{
		std::lock_guard<std::mutex> lk(clients_mu_);
		for (auto &kv : clients_)
			if (!kv.second->dead)
				snapshot.push_back(kv.second);
	}
	std::vector<ClientInfo> out;
	for (auto &c : snapshot) {
		std::lock_guard<std::mutex> lk(c->mu);
		ClientInfo info;
		info.name = c->name;
		info.address = c->address;
		info.streaming = c->streaming;
		if (c->streaming)
			info.format =
				"pcm " + std::to_string(c->out_rate) + " Hz " + std::to_string(c->out_channels) + " ch";
		out.push_back(std::move(info));
	}
	return out;
}

// Caller holds c.mu.
void Server::handle_cleartext(Client &c, const std::string &text)
{
	auto fail = [&](const char *reason, const std::string &why) {
		log(LogLevel::Warning, "handshake failed: " + why);
		c.send_text(message("server/error", {{"reason", reason}}));
		c.drain(std::chrono::milliseconds(100));
		c.close();
	};
	json j = json::parse(text, nullptr, false);
	if (j.is_discarded() || !j.is_object())
		return fail("malformed", "invalid JSON");
	std::string type = str_field(j, "type");
	const json &p = obj_field(j, "payload");

	if (c.phase == Client::WaitInit) {
		if (type != "client/init")
			return fail("malformed", "expected client/init, got " + type);
		if (int_field(p, "version") != 1)
			return fail("unsupported_version", "client version");
		std::string suite = str_field(p, "suite");
		if (suite != SUITE_CHACHAPOLY)
			// ponytail: AES-GCM suite not implemented; aiosendspin/LedFx default to ChaChaPoly.
			return fail("unsupported_suite", "suite " + suite);
		Bytes rs;
		if (!b64url_decode(str_field(p, "client_id"), rs) || rs.size() != 32)
			return fail("malformed", "bad client_id");
		Key32 remote;
		std::copy(rs.begin(), rs.end(), remote.begin());

		std::string server_init = message("server/init", {{"server_id", server_id_}, {"version", 1}});
		Key32 psk = sentinel_psk();
		c.noise = std::make_unique<NoiseInitiator>(cfg_.private_key, remote, text + server_init, psk);
		// psk_category is ignored by older clients and required by spec rc1+.
		std::string msg1_payload = json{{"psk_id", psk_id_for(psk)}, {"psk_category", "sn"}}.dump();
		Bytes msg1 = c.noise->write_message1(msg1_payload);
		c.send_text(server_init);
		c.send_text(message("noise/handshake", {{"data", b64url_encode(msg1.data(), msg1.size())}}));
		c.phase = Client::WaitHandshake;
		return;
	}
	if (c.phase == Client::WaitHandshake) {
		if (type == "client/goodbye" || type == "client/error") {
			log(LogLevel::Warning, "client rejected handshake: " + text.substr(0, 200));
			c.close();
			return;
		}
		if (type != "noise/handshake")
			return fail("malformed", "expected noise/handshake, got " + type);
		Bytes msg2;
		std::string payload;
		if (!b64url_decode(str_field(p, "data"), msg2) ||
		    !c.noise->read_message2(msg2.data(), msg2.size(), payload))
			return fail("malformed", "noise message 2 failed authentication");
		c.phase = Client::WaitHello;
		c.send_json(message("server/hello", {{"name", cfg_.name}}));
	}
}

// Caller holds c.mu.
void Server::handle_json(Client &c, const std::string &text, int64_t received_us)
{
	json j = json::parse(text, nullptr, false);
	if (j.is_discarded() || !j.is_object())
		return;
	std::string type = str_field(j, "type");
	const json &p = obj_field(j, "payload");

	if (type == "client/time") {
		json resp = {{"client_transmitted", int_field(p, "client_transmitted")},
			     {"server_received", received_us},
			     {"server_transmitted", now_us()}};
		c.send_json(message("server/time", resp));
	} else if (type == "client/hello") {
		c.name = str_field(p, "name", "?").substr(0, 64);
		c.player = false;
		auto roles = p.find("supported_roles");
		if (roles != p.end() && roles->is_array())
			for (auto &r : *roles)
				if (r.is_string() && r.get<std::string>() == "player@v1")
					c.player = true;
		auto pm = p.find("supported_pair_methods");
		c.legacy_header = p.contains("trust_level") || (pm != p.end() && pm->is_array());
		c.formats.clear();
		auto fmts = obj_field(p, "player@v1_support").find("supported_formats");
		if (fmts != obj_field(p, "player@v1_support").end() && fmts->is_array()) {
			for (auto &f : *fmts) {
				if (!f.is_object())
					continue;
				Format fmt;
				fmt.codec = str_field(f, "codec");
				fmt.channels = (int)int_field(f, "channels");
				fmt.sample_rate = (int)int_field(f, "sample_rate");
				fmt.bit_depth = (int)int_field(f, "bit_depth");
				c.formats.push_back(fmt);
			}
		}
		log(LogLevel::Info, "client '" + c.name + "' hello (" + (c.legacy_header ? "legacy" : "rc1+") +
					    " protocol, player=" + (c.player ? "yes" : "no") + ")");
		if (!c.player) {
			log(LogLevel::Warning, "client '" + c.name + "' has no player@v1 role; ignoring");
			return;
		}
		c.phase = Client::Active;
		c.send_json(
			message("server/activate", {{"activities", {"playback"}}, {"active_roles", {"player@v1"}}}));
		c.send_json(
			message("group/update",
				{{"playback_state", "playing"}, {"group_id", group_id_}, {"group_name", cfg_.name}}));
	} else if (type == "client/state") {
		auto av = p.find("available");
		if (av != p.end() && av->is_boolean())
			c.available = av->get<bool>();
		else if (av == p.end())
			c.available = true;
		const json &pl = obj_field(p, "player");
		if (!pl.empty()) {
			c.have_player_state = true;
			int64_t delay = int_field(pl, "output_delay_ms", int_field(pl, "static_delay_ms"));
			c.delay_ms = (int)std::clamp<int64_t>(delay, 0, 10000);
			c.min_buffer_ms = (int)std::clamp<int64_t>(int_field(pl, "min_buffer_ms"), 0, 10000);
		}
		if (!c.available && c.streaming) {
			c.send_json(message("stream/end", json::object()));
			c.streaming = false;
		}
	} else if (type == "client/goodbye") {
		log(LogLevel::Info, "client '" + c.name + "' goodbye: " + p.dump().substr(0, 200));
		c.close();
	}
}

// Caller holds c.mu.
void Server::start_stream_if_ready(Client &c, int channels, int sample_rate)
{
	if (c.phase != Client::Active || !c.player || !c.available || !c.have_player_state)
		return;
	if (c.streaming && c.out_rate == sample_rate)
		return;
	const Format *pick = nullptr;
	for (auto &f : c.formats) {
		// ponytail: PCM 16-bit only, no resampling; add FLAC/resampler when a client needs it.
		if (f.codec == "pcm" && f.bit_depth == 16 && f.sample_rate == sample_rate &&
		    (f.channels == 1 || f.channels == 2) && f.channels <= std::max(channels, 1)) {
			pick = &f;
			break;
		}
	}
	if (!pick) {
		if (!c.unsupported_logged)
			log(LogLevel::Warning, "client '" + c.name + "' supports no PCM 16-bit format at " +
						       std::to_string(sample_rate) + " Hz");
		c.unsupported_logged = true;
		return;
	}
	c.out_channels = pick->channels;
	c.out_rate = sample_rate;
	json player = {{"codec", "pcm"}, {"sample_rate", sample_rate}, {"channels", c.out_channels}, {"bit_depth", 16}};
	c.send_json(message("stream/start", {{"server_transmitted", now_us()}, {"player", player}}));
	c.streaming = true;
	log(LogLevel::Info, "streaming to '" + c.name + "': pcm " + std::to_string(sample_rate) + " Hz " +
				    std::to_string(c.out_channels) + " ch");
}

void Server::push_audio(const int16_t *pcm, size_t frames, int channels, int sample_rate)
{
	if (frames == 0 || channels <= 0 || sample_rate <= 0)
		return;
	std::vector<std::shared_ptr<Client>> snapshot;
	bool any_dead = false;
	{
		std::lock_guard<std::mutex> lk(clients_mu_);
		for (auto &kv : clients_) {
			if (kv.second->dead)
				any_dead = true;
			else
				snapshot.push_back(kv.second);
		}
	}
	if (any_dead)
		reap_dead();

	// One timeline for all clients so they stay in sync with each other.
	int64_t now = now_us();
	int64_t lead = (int64_t)cfg_.lead_ms * 1000;
	for (auto &c : snapshot) {
		std::lock_guard<std::mutex> lk(c->mu);
		lead = std::max(lead, ((int64_t)c->min_buffer_ms + c->delay_ms + 20) * 1000);
	}
	int64_t target = now + lead;
	if (sample_rate != last_rate_ || std::llabs(next_ts_ - target) > 80000)
		next_ts_ = target;
	last_rate_ = sample_rate;
	int64_t ts = next_ts_;
	next_ts_ += (int64_t)frames * 1000000 / sample_rate;

	std::vector<uint8_t> buf;
	for (auto &c : snapshot) {
		std::lock_guard<std::mutex> lk(c->mu);
		start_stream_if_ready(*c, channels, sample_rate);
		if (!c->streaming)
			continue;
		// Slow/stalled client: drop audio (before encrypting, so nonces stay in order).
		if (c->queued() > MAX_QUEUED_BYTES) {
			if (!c->drop_logged)
				log(LogLevel::Warning, "client '" + c->name + "' is too slow; dropping audio");
			c->drop_logged = true;
			continue;
		}
		c->drop_logged = false;
		size_t header = c->legacy_header ? 9 : 13;
		buf.assign(header + frames * c->out_channels * 2, 0);
		buf[0] = MSG_PLAYER_AUDIO;
		put_be(&buf[1], (uint64_t)ts, 8);
		if (!c->legacy_header) {
			int64_t ahead = ts - now_us();
			put_be(&buf[9], ahead < 0 ? 0 : (ahead > 0xFFFFFFFFLL ? 0xFFFFFFFFu : (uint32_t)ahead), 4);
		}
		uint8_t *out = buf.data() + header;
		for (size_t i = 0; i < frames; i++) {
			const int16_t *in = pcm + i * channels;
			int16_t s[2];
			if (c->out_channels == 1) {
				int sum = 0;
				for (int ch = 0; ch < channels; ch++)
					sum += in[ch];
				s[0] = (int16_t)(sum / channels);
			} else {
				s[0] = in[0];
				s[1] = channels > 1 ? in[1] : in[0];
			}
			for (int ch = 0; ch < c->out_channels; ch++) {
				*out++ = (uint8_t)(s[ch] & 0xff); // little-endian PCM
				*out++ = (uint8_t)((uint16_t)s[ch] >> 8);
			}
		}
		c->send_plain(buf.data(), buf.size());
	}
}

} // namespace sendspin
