#include "sendspin/crypto.h"

#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#elif defined(__APPLE__)
#include <Security/SecRandom.h>
#else
#include <cerrno>
#include <sys/random.h>
#endif

namespace sendspin {

namespace {

constexpr uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline uint32_t rotr(uint32_t x, int n)
{
	return (x >> n) | (x << (32 - n));
}

struct Sha256 {
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	uint8_t buf[64];
	size_t buf_len = 0;
	uint64_t total = 0;

	void block(const uint8_t *p)
	{
		uint32_t w[64];
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 |
			       p[i * 4 + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t t1 =
				hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
			uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
			hh = g;
			g = f;
			f = e;
			e = d + t1;
			d = c;
			c = b;
			b = a;
			a = t1 + t2;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
		h[5] += f;
		h[6] += g;
		h[7] += hh;
	}

	void update(const uint8_t *p, size_t n)
	{
		total += n;
		while (n > 0) {
			size_t take = 64 - buf_len < n ? 64 - buf_len : n;
			memcpy(buf + buf_len, p, take);
			buf_len += take;
			p += take;
			n -= take;
			if (buf_len == 64) {
				block(buf);
				buf_len = 0;
			}
		}
	}

	Key32 final()
	{
		uint64_t bits = total * 8;
		uint8_t pad = 0x80;
		update(&pad, 1);
		uint8_t zero = 0;
		while (buf_len != 56)
			update(&zero, 1);
		uint8_t len_be[8];
		for (int i = 0; i < 8; i++)
			len_be[i] = (uint8_t)(bits >> (56 - 8 * i));
		update(len_be, 8);
		Key32 out;
		for (int i = 0; i < 8; i++)
			for (int j = 0; j < 4; j++)
				out[i * 4 + j] = (uint8_t)(h[i] >> (24 - 8 * j));
		return out;
	}
};

} // namespace

Key32 sha256(const uint8_t *data, size_t len)
{
	Sha256 s;
	s.update(data, len);
	return s.final();
}

Key32 hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len)
{
	uint8_t k[64] = {0};
	if (key_len > 64) {
		Key32 hk = sha256(key, key_len);
		memcpy(k, hk.data(), 32);
	} else {
		memcpy(k, key, key_len);
	}
	uint8_t ipad[64], opad[64];
	for (int i = 0; i < 64; i++) {
		ipad[i] = k[i] ^ 0x36;
		opad[i] = k[i] ^ 0x5c;
	}
	Sha256 in;
	in.update(ipad, 64);
	in.update(data, len);
	Key32 inner = in.final();
	Sha256 out;
	out.update(opad, 64);
	out.update(inner.data(), 32);
	return out.final();
}

bool random_bytes(uint8_t *buf, size_t len)
{
#if defined(_WIN32)
	return BCryptGenRandom(nullptr, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__)
	return SecRandomCopyBytes(kSecRandomDefault, len, buf) == errSecSuccess;
#else
	while (len > 0) {
		ssize_t n = getrandom(buf, len, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		buf += n;
		len -= (size_t)n;
	}
	return true;
#endif
}

static const char B64URL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string b64url_encode(const uint8_t *data, size_t len)
{
	std::string out;
	out.reserve((len + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < len; i += 3) {
		uint32_t v = data[i] << 16 | data[i + 1] << 8 | data[i + 2];
		out += B64URL[v >> 18 & 63];
		out += B64URL[v >> 12 & 63];
		out += B64URL[v >> 6 & 63];
		out += B64URL[v & 63];
	}
	if (len - i == 1) {
		uint32_t v = data[i] << 16;
		out += B64URL[v >> 18 & 63];
		out += B64URL[v >> 12 & 63];
	} else if (len - i == 2) {
		uint32_t v = data[i] << 16 | data[i + 1] << 8;
		out += B64URL[v >> 18 & 63];
		out += B64URL[v >> 12 & 63];
		out += B64URL[v >> 6 & 63];
	}
	return out;
}

bool b64url_decode(const std::string &in, Bytes &out)
{
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	for (char c : in) {
		int v;
		if (c >= 'A' && c <= 'Z')
			v = c - 'A';
		else if (c >= 'a' && c <= 'z')
			v = c - 'a' + 26;
		else if (c >= '0' && c <= '9')
			v = c - '0' + 52;
		else if (c == '-' || c == '+')
			v = 62;
		else if (c == '_' || c == '/')
			v = 63;
		else if (c == '=')
			break;
		else
			return false;
		acc = acc << 6 | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back((uint8_t)(acc >> bits));
		}
	}
	return true;
}

std::string hex_encode(const uint8_t *data, size_t len)
{
	static const char H[] = "0123456789abcdef";
	std::string s;
	for (size_t i = 0; i < len; i++) {
		s += H[data[i] >> 4];
		s += H[data[i] & 15];
	}
	return s;
}

bool hex_decode(const std::string &in, Bytes &out)
{
	if (in.size() % 2)
		return false;
	out.clear();
	auto nib = [](char c) -> int {
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'a' && c <= 'f')
			return c - 'a' + 10;
		if (c >= 'A' && c <= 'F')
			return c - 'A' + 10;
		return -1;
	};
	for (size_t i = 0; i < in.size(); i += 2) {
		int a = nib(in[i]), b = nib(in[i + 1]);
		if (a < 0 || b < 0)
			return false;
		out.push_back((uint8_t)(a << 4 | b));
	}
	return true;
}

} // namespace sendspin
