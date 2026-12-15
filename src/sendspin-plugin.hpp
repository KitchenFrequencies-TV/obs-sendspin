// Interface between the module entry point and the settings dialog.
// All functions are called from the OBS UI thread.
#pragma once

#include <string>
#include <vector>

#include "sendspin/server.h"

struct PluginSettings {
	bool enabled = true;
	int port = 8927;
	std::string name = "OBS";
	int mix = 0; // OBS audio track index (0 = track 1)
	int lead_ms = 300;
	bool mdns = true;
};

PluginSettings plugin_settings();

// Persist settings and restart the server with them. On failure, error explains why.
bool plugin_apply_settings(const PluginSettings &settings, std::string &error);

bool plugin_server_running();
std::string plugin_last_error();
std::vector<sendspin::ClientInfo> plugin_clients();
