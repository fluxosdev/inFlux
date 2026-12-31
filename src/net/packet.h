#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Packets on their way through the network code. Each layer adds its header in front of the data
 * when sending, and removes it when receiving, without moving the rest.
 */
struct packet {
    struct packet *next; /* in whichever queue it is on */
    uint8_t *data;
    size_t size;
    uint8_t buffer[];
};

/* Room for the headers of all layers together, which is a multiple of 16. */
#define PACKET_HEADROOM 80

/* Create a packet with undefined contents of a given size, and PACKET_HEADROOM bytes for headers.
 * Returns NULL if memory is exhausted. */
struct packet *packet_create(size_t size);
void packet_free(struct packet *packet);

/* Make room for a header in front of the data, and return where it goes. */
void *packet_add_header(struct packet *packet, size_t size);

/* Remove a header, which must be there. */
void packet_remove_header(struct packet *packet, size_t size);

/* Packets one after another. Zero-initialised is empty. */
struct packet_queue {
    struct packet *first, *last;
    size_t count;
};

void packet_queue_add(struct packet_queue *queue, struct packet *packet);
void packet_queue_add_first(struct packet_queue *queue, struct packet *packet);
struct packet *packet_queue_take(struct packet_queue *queue); /* NULL if it is empty */
void packet_queue_clear(struct packet_queue *queue);

/* Numbers as they are sent, with the highest byte first. As these are no integers, it does not
 * compile to use one without converting it, and they can be anywhere in memory. */
struct net16 {
    uint8_t bytes[2];
};

struct net32 {
    uint8_t bytes[4];
};

static inline uint16_t get16(struct net16 value)
{
    return (uint16_t)(value.bytes[0] << 8 | value.bytes[1]);
}

static inline uint32_t get32(struct net32 value)
{
    return (uint32_t)value.bytes[0] << 24 | (uint32_t)value.bytes[1] << 16 |
           (uint32_t)value.bytes[2] << 8 | value.bytes[3];
}

static inline struct net16 make16(unsigned value)
{
    return (struct net16){ { (uint8_t)(value >> 8), (uint8_t)value } };
}

static inline struct net32 make32(uint32_t value)
{
    return (struct net32){ { (uint8_t)(value >> 24), (uint8_t)(value >> 16),
                             (uint8_t)(value >> 8), (uint8_t)value } };
}

/*
 * The checksum of the Internet protocols. checksum_add() adds data to a sum that starts at 0; all
 * parts but the last must have an even size. checksum_finish() gives what goes into the header, or
 * 0 for data that includes a correct checksum.
 */
uint32_t checksum_add(uint32_t sum, const void *data, size_t size);
uint16_t checksum_finish(uint32_t sum);

/* Start a sum for TCP or UDP, which also covers a few things from the IP header. */
uint32_t checksum_start(uint32_t source, uint32_t target, uint8_t protocol, size_t size);
