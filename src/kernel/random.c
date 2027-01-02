#include "kernel/random.h"

#include <stdbool.h>

#include "abi/time.h"
#include "arch/x86_64/cpu.h"
#include "drivers/rtc.h"
#include "lib/chacha20.h"
#include "lib/string.h"
#include "proc/spinlock.h"

/*
 * What is hard to predict is collected in a pool: numbers from the generator of the CPU if it has
 * one, the time, and how long things take and when interrupts happen, down to single cycles of the
 * CPU. The pool goes into the key of a cipher, ChaCha20, whose output are the random bytes. The key
 * is replaced each time, so that the ones that were made before cannot be found out later.
 *
 * SipHash-2-4, with a key from there, is for what others on the network see.
 */

#define ENTROPY_ROUNDS 256

#define CPUID_FEATURES 1
#define CPUID_RDRAND   (1u << 30) /* in ECX */
#define RDRAND_ATTEMPTS 10

static struct spinlock lock; /* protects the next three */
static uint64_t pool[4];
static uint32_t cipher_key[CHACHA20_KEY_WORDS];
static bool has_generator;

static uint64_t key[2];
static uint64_t counter;

/* --- SipHash --------------------------------------------------------------- */

static uint64_t rotate(uint64_t value, int bits)
{
    return value << bits | value >> (64 - bits);
}

static void mix(uint64_t v[4], int rounds)
{
    while (rounds-- > 0) {
        v[0] += v[1];
        v[1] = rotate(v[1], 13) ^ v[0];
        v[0] = rotate(v[0], 32);
        v[2] += v[3];
        v[3] = rotate(v[3], 16) ^ v[2];
        v[0] += v[3];
        v[3] = rotate(v[3], 21) ^ v[0];
        v[2] += v[1];
        v[1] = rotate(v[1], 17) ^ v[2];
        v[2] = rotate(v[2], 32);
    }
}

uint64_t random_hash(const void *data, size_t size)
{
    uint64_t v[4] = {
        key[0] ^ 0x736F6D6570736575, key[1] ^ 0x646F72616E646F6D,
        key[0] ^ 0x6C7967656E657261, key[1] ^ 0x7465646279746573,
    };
    const uint8_t *bytes = data;
    uint64_t last = (uint64_t)size << 56;
    for (; size >= 8; size -= 8, bytes += 8) {
        uint64_t word;
        memcpy(&word, bytes, sizeof(word));
        v[3] ^= word;
        mix(v, 2);
        v[0] ^= word;
    }
    for (size_t i = 0; i < size; i++)
        last |= (uint64_t)bytes[i] << (8 * i);
    v[3] ^= last;
    mix(v, 2);
    v[0] ^= last;
    v[2] ^= 0xFF;
    mix(v, 4);
    return v[0] ^ v[1] ^ v[2] ^ v[3];
}

uint32_t random_number(void)
{
    uint64_t number = __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED);
    return (uint32_t)random_hash(&number, sizeof(number));
}

/* --- Random bytes ---------------------------------------------------------- */

static bool find_generator(void)
{
    uint32_t eax = CPUID_FEATURES, ebx, ecx = 0, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    return ecx & CPUID_RDRAND;
}

static uint64_t ask_generator(void)
{
    uint64_t value = 0;
    bool valid = false;
    for (int i = 0; has_generator && i < RDRAND_ATTEMPTS && !valid; i++)
        __asm__ volatile("rdrand %0" : "=r"(value), "=@ccc"(valid));
    return valid ? value : 0;
}

/* Needs the lock. */
static void add_to_pool(uint64_t value)
{
    pool[3] ^= value;
    mix(pool, 1);
    pool[0] ^= value;
}

void random_add_time(void)
{
    spin_acquire(&lock);
    add_to_pool(read_tsc());
    spin_release(&lock);
}

void random_bytes(void *buffer, size_t size)
{
    static const uint32_t nonce[CHACHA20_NONCE_WORDS];
    uint32_t block[CHACHA20_BLOCK_SIZE / sizeof(uint32_t)], own_key[CHACHA20_KEY_WORDS];

    /* Half of a block is the next key, and the other half one for just this call. */
    uint64_t flags = spin_lock(&lock);
    add_to_pool(read_tsc());
    add_to_pool(ask_generator());
    for (int i = 0; i < CHACHA20_KEY_WORDS; i++)
        cipher_key[i] ^= (uint32_t)(pool[i / 2] >> (i % 2 * 32));
    chacha20_block(cipher_key, nonce, 0, (uint8_t *)block);
    memcpy(cipher_key, block, sizeof(cipher_key));
    spin_unlock(&lock, flags);
    memcpy(own_key, block + CHACHA20_KEY_WORDS, sizeof(own_key));

    uint8_t *bytes = buffer;
    for (uint32_t number = 0; size > 0; number++) {
        size_t part = size < sizeof(block) ? size : sizeof(block);
        chacha20_block(own_key, nonce, number, (uint8_t *)block);
        memcpy(bytes, block, part);
        bytes += part;
        size -= part;
    }
    memset(block, 0, sizeof(block));
    memset(own_key, 0, sizeof(own_key));
}

void random_init(void)
{
    struct date_time now;
    rtc_read(&now);
    has_generator = find_generator();
    uint64_t flags = spin_lock(&lock);
    add_to_pool((uint64_t)now.year << 40 | (uint64_t)now.month << 32 | now.day << 24 |
                now.hour << 16 | now.minute << 8 | now.second);
    for (int round = 0; round < ENTROPY_ROUNDS; round++) {
        inb(0x80); /* takes a while, and not always the same */
        add_to_pool(read_tsc());
        add_to_pool(ask_generator());
    }
    spin_unlock(&lock, flags);
    random_bytes(key, sizeof(key));
}
