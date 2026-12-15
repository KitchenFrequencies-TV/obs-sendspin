/*
obs-sendspin: stream OBS audio to Sendspin clients
Copyright (C) 2026 guilhermewolf

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <memory>

#include "sendspin-plugin.hpp"
#include "settings-dialog.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Sendspin.Name");
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Sendspin.Description");
}

namespace {

constexpr uint32_t SAMPLE_RATE = 48000;

std::unique_ptr<sendspin::Server> g_server;
PluginSettings g_settings;
sendspin::Key32 g_key{};
bool g_audio_attached = false;
size_t g_attached_mix = 0;
std::string g_last_error;

void audio_cb(void *, size_t, struct audio_data *data)
{
	if (g_server && data->frames)
		g_server->push_audio((const int16_t *)data->data[0], data->frames, 2, (int)SAMPLE_RATE);
}

void log_cb(sendspin::LogLevel lvl, const std::string &msg)
{
	int level = lvl == sendspin::LogLevel::Error     ? LOG_ERROR
		    : lvl == sendspin::LogLevel::Warning ? LOG_WARNING
							 : LOG_INFO;
	obs_log(level, "%s", msg.c_str());
}

// Settings live in <obs config>/plugin_config/obs-sendspin/config.json.
std::string config_path()
{
	char *dir = obs_module_config_path("");
	os_mkdirs(dir);
	bfree(dir);
	char *path = obs_module_config_path("config.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

void save_config()
{
	obs_data_t *cfg = obs_data_create();
	obs_data_set_bool(cfg, "enabled", g_settings.enabled);
	obs_data_set_int(cfg, "port", g_settings.port);
	obs_data_set_string(cfg, "name", g_settings.name.c_str());
	obs_data_set_int(cfg, "mix", g_settings.mix);
	obs_data_set_int(cfg, "lead_ms", g_settings.lead_ms);
	obs_data_set_bool(cfg, "mdns", g_settings.mdns);
	obs_data_set_string(cfg, "private_key", sendspin::hex_encode(g_key.data(), g_key.size()).c_str());
	if (!obs_data_save_json_pretty_safe(cfg, config_path().c_str(), "tmp", "bak"))
		obs_log(LOG_WARNING, "failed to save %s", config_path().c_str());
	obs_data_release(cfg);
}

void load_config()
{
	std::string path = config_path();
	obs_data_t *cfg = obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!cfg)
		cfg = obs_data_create();
	PluginSettings d;
	obs_data_set_default_bool(cfg, "enabled", d.enabled);
	obs_data_set_default_int(cfg, "port", d.port);
	obs_data_set_default_string(cfg, "name", d.name.c_str());
	obs_data_set_default_int(cfg, "mix", d.mix);
	obs_data_set_default_int(cfg, "lead_ms", d.lead_ms);
	obs_data_set_default_bool(cfg, "mdns", d.mdns);

	g_settings.enabled = obs_data_get_bool(cfg, "enabled");
	g_settings.port = (int)obs_data_get_int(cfg, "port");
	g_settings.name = obs_data_get_string(cfg, "name");
	if (g_settings.name.empty())
		g_settings.name = d.name;
	long long mix = obs_data_get_int(cfg, "mix");
	g_settings.mix = mix < 0 || mix >= MAX_AUDIO_MIXES ? 0 : (int)mix;
	g_settings.lead_ms = (int)obs_data_get_int(cfg, "lead_ms");
	g_settings.mdns = obs_data_get_bool(cfg, "mdns");

	sendspin::Bytes kb;
	bool have_key = sendspin::hex_decode(obs_data_get_string(cfg, "private_key"), kb) && kb.size() == 32;
	if (have_key)
		std::copy(kb.begin(), kb.end(), g_key.begin());
	else
		sendspin::random_bytes(g_key.data(), g_key.size());
	obs_data_release(cfg);

	save_config(); // write defaults and the key so users can find the file
	obs_log(LOG_INFO, "config: %s", path.c_str());
}

void stop_server()
{
	if (g_audio_attached) {
		// Waits for any in-flight audio callback, so g_server is safe to reset afterwards.
		obs_remove_raw_audio_callback(g_attached_mix, audio_cb, nullptr);
		g_audio_attached = false;
	}
	if (g_server) {
		g_server->stop();
		g_server.reset();
	}
}

bool start_server()
{
	g_last_error.clear();
	if (!g_settings.enabled) {
		obs_log(LOG_INFO, "server disabled in settings");
		return true;
	}
	sendspin::ServerConfig sc;
	sc.port = g_settings.port;
	sc.name = g_settings.name;
	sc.lead_ms = g_settings.lead_ms;
	sc.mdns = g_settings.mdns;
	sc.private_key = g_key;
	sc.log = log_cb;

	auto server = std::make_unique<sendspin::Server>(sc);
	std::string err;
	if (!server->start(err)) {
		g_last_error = err;
		obs_log(LOG_ERROR, "failed to start server: %s", err.c_str());
		return false;
	}
	g_server = std::move(server);

	// OBS converts the mix to 48 kHz interleaved stereo s16 for us.
	struct audio_convert_info conv = {};
	conv.samples_per_sec = SAMPLE_RATE;
	conv.format = AUDIO_FORMAT_16BIT;
	conv.speakers = SPEAKERS_STEREO;
	g_attached_mix = (size_t)g_settings.mix;
	obs_add_raw_audio_callback(g_attached_mix, &conv, audio_cb, nullptr);
	g_audio_attached = true;
	obs_log(LOG_INFO, "streaming audio track %zu", g_attached_mix + 1);
	return true;
}

} // namespace

PluginSettings plugin_settings()
{
	return g_settings;
}

bool plugin_apply_settings(const PluginSettings &settings, std::string &error)
{
	g_settings = settings;
	save_config();
	stop_server();
	bool ok = start_server();
	error = g_last_error;
	return ok;
}

bool plugin_server_running()
{
	return g_server != nullptr;
}

std::string plugin_last_error()
{
	return g_last_error;
}

std::vector<sendspin::ClientInfo> plugin_clients()
{
	return g_server ? g_server->clients() : std::vector<sendspin::ClientInfo>{};
}

bool obs_module_load(void)
{
	obs_log(LOG_INFO, "loading version %s", PLUGIN_VERSION);
	load_config();
	settings_dialog_register();
	return true;
}

// Start after all modules have loaded (same lifecycle as obs-websocket).
void obs_module_post_load(void)
{
	start_server();
}

void obs_module_unload(void)
{
	stop_server();
	obs_log(LOG_INFO, "unloaded");
}
