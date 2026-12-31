#pragma once

#include <stdint.h>

/* ChaCha20 (RFC 8439), a cipher that is also a good source of random numbers. Shared by the kernel
 * and user programs. */
#define CHACHA20_KEY_WORDS   8
#define CHACHA20_NONCE_WORDS 3
#define CHACHA20_BLOCK_SIZE  64

/* Make a block of bytes that nobody can tell from random ones without the key. The same key, nonce
 * and counter always give the same block. */
void chacha20_block(const uint32_t key[CHACHA20_KEY_WORDS],
                    const uint32_t nonce[CHACHA20_NONCE_WORDS], uint32_t counter,
                    uint8_t block[CHACHA20_BLOCK_SIZE]);
