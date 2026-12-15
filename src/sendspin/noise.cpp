#include "sendspin/noise.h"

#include <cstring>
#include <stdexcept>

#include "monocypher/monocypher.h"

namespace sendspin {

namespace {

const char PROTOCOL_NAME[] = "Noise_KKpsk2_25519_ChaChaPoly_SHA256";

// Noise HKDF with HASHLEN = 32; writes num_outputs (2 or 3) 32-byte outputs.
void hkdf(const Key32 &ck, const uint8_t *ikm, size_t ikm_len, int num_outputs, Key32 *out)
{
	Key32 temp = hmac_sha256(ck.data(), 32, ikm, ikm_len);
	uint8_t one = 0x01;
	out[0] = hmac_sha256(temp.data(), 32, &one, 1);
	uint8_t buf[33];
	memcpy(buf, out[0].data(), 32);
	buf[32] = 0x02;
	out[1] = hmac_sha256(temp.data(), 32, buf, 33);
	if (num_outputs == 3) {
		memcpy(buf, out[1].data(), 32);
		buf[32] = 0x03;
		out[2] = hmac_sha256(temp.data(), 32, buf, 33);
	}
	crypto_wipe(temp.data(), 32);
}

Key32 dh(const Key32 &priv, const Key32 &pub)
{
	Key32 out;
	crypto_x25519(out.data(), priv.data(), pub.data());
	return out;
}

void make_nonce(uint64_t n, uint8_t nonce[12])
{
	memset(nonce, 0, 4);
	for (int i = 0; i < 8; i++)
		nonce[4 + i] = (uint8_t)(n >> (8 * i));
}

} // namespace

Key32 x25519_public(const Key32 &priv)
{
	Key32 pub;
	crypto_x25519_public_key(pub.data(), priv.data());
	return pub;
}

void CipherState::init(const uint8_t key[32])
{
	memcpy(k.data(), key, 32);
	has_key = true;
	n = 0;
}

Bytes CipherState::encrypt(const uint8_t *ad, size_t ad_len, const uint8_t *pt, size_t len)
{
	if (!has_key)
		return Bytes(pt, pt + len);
	if (n == UINT64_MAX)
		throw std::runtime_error("noise nonce exhausted");
	Bytes out(len + 16);
	uint8_t nonce[12];
	make_nonce(n++, nonce);
	crypto_aead_ctx ctx;
	crypto_aead_init_ietf(&ctx, k.data(), nonce);
	crypto_aead_write(&ctx, out.data(), out.data() + len, ad, ad_len, pt, len);
	crypto_wipe(&ctx, sizeof ctx);
	return out;
}

bool CipherState::decrypt(const uint8_t *ad, size_t ad_len, const uint8_t *ct, size_t len, Bytes &out)
{
	if (!has_key) {
		out.assign(ct, ct + len);
		return true;
	}
	if (len < 16 || n == UINT64_MAX)
		return false;
	size_t pt_len = len - 16;
	out.resize(pt_len);
	uint8_t nonce[12];
	make_nonce(n, nonce);
	crypto_aead_ctx ctx;
	crypto_aead_init_ietf(&ctx, k.data(), nonce);
	int rc = crypto_aead_read(&ctx, out.data(), ct + pt_len, ad, ad_len, ct, pt_len);
	crypto_wipe(&ctx, sizeof ctx);
	if (rc != 0)
		return false;
	n++; // only advance on success, per the Noise spec
	return true;
}

NoiseInitiator::NoiseInitiator(const Key32 &s_priv, const Key32 &remote_static, const std::string &prologue,
			       const Key32 &psk)
	: s_priv_(s_priv),
	  rs_(remote_static),
	  psk_(psk)
{
	s_pub_ = x25519_public(s_priv_);
	// Protocol name is longer than 32 bytes, so h = HASH(name).
	h_ = sha256((const uint8_t *)PROTOCOL_NAME, sizeof(PROTOCOL_NAME) - 1);
	ck_ = h_;
	mix_hash((const uint8_t *)prologue.data(), prologue.size());
	// KK pre-messages: -> s, <- s
	mix_hash(s_pub_.data(), 32);
	mix_hash(rs_.data(), 32);
}

void NoiseInitiator::mix_hash(const uint8_t *data, size_t len)
{
	Bytes buf(h_.begin(), h_.end());
	buf.insert(buf.end(), data, data + len);
	h_ = sha256(buf.data(), buf.size());
}

void NoiseInitiator::mix_key(const uint8_t *ikm, size_t len)
{
	Key32 out[2];
	hkdf(ck_, ikm, len, 2, out);
	ck_ = out[0];
	cs_.init(out[1].data());
}

void NoiseInitiator::mix_key_and_hash(const uint8_t *ikm, size_t len)
{
	Key32 out[3];
	hkdf(ck_, ikm, len, 3, out);
	ck_ = out[0];
	mix_hash(out[1].data(), 32);
	cs_.init(out[2].data());
}

Bytes NoiseInitiator::encrypt_and_hash(const uint8_t *pt, size_t len)
{
	Bytes ct = cs_.encrypt(h_.data(), 32, pt, len);
	mix_hash(ct.data(), ct.size());
	return ct;
}

bool NoiseInitiator::decrypt_and_hash(const uint8_t *ct, size_t len, Bytes &out)
{
	Key32 h_before = h_;
	if (!cs_.decrypt(h_before.data(), 32, ct, len, out))
		return false;
	mix_hash(ct, len);
	return true;
}

Bytes NoiseInitiator::write_message1(const std::string &payload)
{
	// -> e, es, ss
	if (!random_bytes(e_priv_.data(), 32))
		throw std::runtime_error("no randomness");
	e_pub_ = x25519_public(e_priv_);
	Bytes msg(e_pub_.begin(), e_pub_.end());
	mix_hash(e_pub_.data(), 32);
	mix_key(e_pub_.data(), 32); // psk handshakes also MixKey(e.public_key)
	Key32 es = dh(e_priv_, rs_);
	mix_key(es.data(), 32);
	Key32 ss = dh(s_priv_, rs_);
	mix_key(ss.data(), 32);
	crypto_wipe(es.data(), 32);
	crypto_wipe(ss.data(), 32);
	Bytes ct = encrypt_and_hash((const uint8_t *)payload.data(), payload.size());
	msg.insert(msg.end(), ct.begin(), ct.end());
	return msg;
}

bool NoiseInitiator::read_message2(const uint8_t *msg, size_t len, std::string &payload)
{
	// <- e, ee, se, psk
	if (len < 32 + 16)
		return false;
	Key32 re;
	memcpy(re.data(), msg, 32);
	mix_hash(re.data(), 32);
	mix_key(re.data(), 32);
	Key32 ee = dh(e_priv_, re);
	mix_key(ee.data(), 32);
	Key32 se = dh(s_priv_, re); // initiator side of "se": DH(s, re)
	mix_key(se.data(), 32);
	mix_key_and_hash(psk_.data(), 32);
	crypto_wipe(ee.data(), 32);
	crypto_wipe(se.data(), 32);
	Bytes pt;
	if (!decrypt_and_hash(msg + 32, len - 32, pt))
		return false;
	payload.assign(pt.begin(), pt.end());

	// Split(): initiator sends with the first key, receives with the second.
	Key32 out[2];
	hkdf(ck_, nullptr, 0, 2, out);
	send_.init(out[0].data());
	recv_.init(out[1].data());
	crypto_wipe(e_priv_.data(), 32);
	return true;
}

} // namespace sendspin
