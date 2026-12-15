// Noise_KKpsk2_25519_ChaChaPoly_SHA256, initiator side only (the Sendspin server
// is always the initiator). See https://noiseprotocol.org/noise.html.
#pragma once

#include "sendspin/crypto.h"

namespace sendspin {

struct CipherState {
	Key32 k{};
	bool has_key = false;
	uint64_t n = 0;

	void init(const uint8_t key[32]);
	Bytes encrypt(const uint8_t *ad, size_t ad_len, const uint8_t *pt, size_t len);
	bool decrypt(const uint8_t *ad, size_t ad_len, const uint8_t *ct, size_t len, Bytes &out);
};

class NoiseInitiator {
public:
	NoiseInitiator(const Key32 &s_priv, const Key32 &remote_static, const std::string &prologue, const Key32 &psk);

	Bytes write_message1(const std::string &payload);
	bool read_message2(const uint8_t *msg, size_t len, std::string &payload);

	// Transport mode (valid after read_message2 succeeds).
	Bytes encrypt(const uint8_t *pt, size_t len) { return send_.encrypt(nullptr, 0, pt, len); }
	bool decrypt(const uint8_t *ct, size_t len, Bytes &out) { return recv_.decrypt(nullptr, 0, ct, len, out); }

private:
	void mix_hash(const uint8_t *data, size_t len);
	void mix_key(const uint8_t *ikm, size_t len);
	void mix_key_and_hash(const uint8_t *ikm, size_t len);
	Bytes encrypt_and_hash(const uint8_t *pt, size_t len);
	bool decrypt_and_hash(const uint8_t *ct, size_t len, Bytes &out);

	Key32 ck_{}, h_{};
	CipherState cs_, send_, recv_;
	Key32 s_priv_{}, s_pub_{}, rs_{}, e_priv_{}, e_pub_{}, psk_{};
};

Key32 x25519_public(const Key32 &priv);

} // namespace sendspin
