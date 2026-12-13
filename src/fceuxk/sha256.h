// FCEUXK - standalone SHA-256 (FIPS 180-4) and CRC-32.
// Written for FCEUXK and placed in the public domain; no warranty.

#ifndef FCEUXK_SHA256_H
#define FCEUXK_SHA256_H

#include <stddef.h>
#include <stdint.h>
#include <string>

struct FK_Sha256Context
{
	uint32_t state[8];
	uint64_t length;      // total message length in bytes
	uint8_t block[64];
	size_t used;          // bytes buffered in block
};

void FK_Sha256Init(FK_Sha256Context *ctx);
void FK_Sha256Update(FK_Sha256Context *ctx, const void *data, size_t size);
void FK_Sha256Final(FK_Sha256Context *ctx, uint8_t digest[32]);

// One-shot digest of a buffer.
void FK_Sha256(const void *data, size_t size, uint8_t digest[32]);

// CRC-32 (IEEE 802.3, the zip/zlib polynomial). Pass the previous value to continue; start with 0.
uint32_t FK_Crc32(uint32_t crc, const void *data, size_t size);

// Lowercase hex form (64 characters).
std::string FK_Sha256Hex(const uint8_t digest[32]);
// Parses 64 hex digits (either case). Returns false on any other input.
bool FK_Sha256FromHex(const char *hex, uint8_t digest[32]);

#endif
