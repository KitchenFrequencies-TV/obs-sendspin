// Small crypto helpers for the Sendspin Noise handshake.
// X25519 and ChaCha20-Poly1305 come from Monocypher; SHA-256/HMAC/HKDF live here.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sendspin {

using Bytes = std::vector<uint8_t>;
using Key32 = std::array<uint8_t, 32>;

Key32 sha256(const uint8_t *data, size_t len);
Key32 hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len);

// Fill buf with cryptographically secure random bytes. Returns false on failure.
bool random_bytes(uint8_t *buf, size_t len);

std::string b64url_encode(const uint8_t *data, size_t len); // no padding
bool b64url_decode(const std::string &in, Bytes &out);      // accepts no padding

std::string hex_encode(const uint8_t *data, size_t len);
bool hex_decode(const std::string &in, Bytes &out);

} // namespace sendspin
