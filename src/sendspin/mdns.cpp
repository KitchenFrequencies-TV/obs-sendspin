#include "sendspin/mdns.h"

#if defined(__APPLE__) || defined(SENDSPIN_HAVE_DNS_SD)
#include <dns_sd.h>
#if defined(_WIN32)
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

namespace sendspin {

bool MdnsAdvertiser::start(int port, const std::string &name, const std::string &path)
{
	stop();
	TXTRecordRef txt;
	TXTRecordCreate(&txt, 0, nullptr);
	TXTRecordSetValue(&txt, "path", (uint8_t)path.size(), path.data());
	TXTRecordSetValue(&txt, "name", (uint8_t)(name.size() > 255 ? 255 : name.size()), name.data());
	DNSServiceRef ref = nullptr;
	// The registration lives as long as the ref; no callback needed.
	DNSServiceErrorType err = DNSServiceRegister(&ref, 0, 0, name.c_str(), "_sendspin-server._tcp", nullptr,
						     nullptr, htons((uint16_t)port), TXTRecordGetLength(&txt),
						     TXTRecordGetBytesPtr(&txt), nullptr, nullptr);
	TXTRecordDeallocate(&txt);
	if (err != kDNSServiceErr_NoError)
		return false;
	ref_ = ref;
	return true;
}

void MdnsAdvertiser::stop()
{
	if (ref_)
		DNSServiceRefDeallocate((DNSServiceRef)ref_);
	ref_ = nullptr;
}

} // namespace sendspin

#else

namespace sendspin {
// ponytail: no mDNS on this platform yet (Windows: DnsServiceRegister); users enter the URL manually.
bool MdnsAdvertiser::start(int, const std::string &, const std::string &)
{
	return false;
}
void MdnsAdvertiser::stop() {}
} // namespace sendspin

#endif
