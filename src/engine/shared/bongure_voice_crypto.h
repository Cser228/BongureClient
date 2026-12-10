/* HMAC-SHA256 helpers for the Bongure Client voice chat.
   Ported from BestClient (MIT License, Copyright (c) 2026 BestProject),
   src/engine/shared/bestclient_indicator_protocol.cpp.
   Kept standalone on purpose: Bongure Client does not vendor
   bestclient_indicator_protocol.* and voice chat only needs HMAC. */

#ifndef ENGINE_SHARED_BONGURE_VOICE_CRYPTO_H
#define ENGINE_SHARED_BONGURE_VOICE_CRYPTO_H

#include <base/hash.h>
#include <base/hash_ctxt.h>

#include <cstdint>
#include <cstring>

namespace BcVoiceCrypto
{
	static constexpr int HMAC_SIZE = SHA256_DIGEST_LENGTH;

	inline SHA256_DIGEST HmacSha256(const char *pSecret, const uint8_t *pData, int DataSize)
	{
		constexpr int BLOCK_SIZE = 64;

		unsigned char aKey[BLOCK_SIZE] = {};
		if(pSecret != nullptr && pSecret[0] != '\0')
		{
			const int SecretLength = (int)strlen(pSecret);
			if(SecretLength > BLOCK_SIZE)
			{
				const SHA256_DIGEST HashedKey = sha256(pSecret, SecretLength);
				memcpy(aKey, HashedKey.data, sizeof(HashedKey.data));
			}
			else
			{
				memcpy(aKey, pSecret, SecretLength);
			}
		}

		unsigned char aInnerPad[BLOCK_SIZE];
		unsigned char aOuterPad[BLOCK_SIZE];
		for(int i = 0; i < BLOCK_SIZE; ++i)
		{
			aInnerPad[i] = aKey[i] ^ 0x36;
			aOuterPad[i] = aKey[i] ^ 0x5c;
		}

		SHA256_CTX Inner;
		sha256_init(&Inner);
		sha256_update(&Inner, aInnerPad, sizeof(aInnerPad));
		if(pData != nullptr && DataSize > 0)
			sha256_update(&Inner, pData, DataSize);
		const SHA256_DIGEST InnerDigest = sha256_finish(&Inner);

		SHA256_CTX Outer;
		sha256_init(&Outer);
		sha256_update(&Outer, aOuterPad, sizeof(aOuterPad));
		sha256_update(&Outer, InnerDigest.data, sizeof(InnerDigest.data));
		return sha256_finish(&Outer);
	}

	inline bool ConstantTimeEqual(const SHA256_DIGEST &A, const SHA256_DIGEST &B)
	{
		unsigned char Diff = 0;
		for(size_t i = 0; i < sizeof(A.data); ++i)
			Diff |= (unsigned char)(A.data[i] ^ B.data[i]);
		return Diff == 0;
	}
} // namespace BcVoiceCrypto

#endif
