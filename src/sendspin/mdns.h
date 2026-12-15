// Advertise the server as _sendspin-server._tcp so clients can discover it.
#pragma once

#include <string>

namespace sendspin {

class MdnsAdvertiser {
public:
	~MdnsAdvertiser() { stop(); }
	// Returns false if mDNS is unavailable on this platform/build.
	bool start(int port, const std::string &name, const std::string &path);
	void stop();

private:
	void *ref_ = nullptr;
};

} // namespace sendspin
