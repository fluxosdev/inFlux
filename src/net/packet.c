#include "net/packet.h"

#include "kernel/panic.h"
#include "mm/heap.h"

struct packet *packet_create(size_t size)
{
    struct packet *packet = kmalloc(sizeof(*packet) + PACKET_HEADROOM + size);
    if (!packet)
        return NULL;
    packet->next = NULL;
    packet->data = packet->buffer + PACKET_HEADROOM;
    packet->size = size;
    return packet;
}

void packet_free(struct packet *packet)
{
    kfree(packet);
}

void *packet_add_header(struct packet *packet, size_t size)
{
    if ((size_t)(packet->data - packet->buffer) < size)
        panic("net: no room for a header of %zu bytes", size);
    packet->data -= size;
    packet->size += size;
    return packet->data;
}

void packet_remove_header(struct packet *packet, size_t size)
{
    if (packet->size < size)
        panic("net: a packet of %zu bytes has no header of %zu", packet->size, size);
    packet->data += size;
    packet->size -= size;
}

void packet_queue_add(struct packet_queue *queue, struct packet *packet)
{
    packet->next = NULL;
    if (queue->first)
        queue->last->next = packet;
    else
        queue->first = packet;
    queue->last = packet;
    queue->count++;
}

void packet_queue_add_first(struct packet_queue *queue, struct packet *packet)
{
    packet->next = queue->first;
    if (!queue->first)
        queue->last = packet;
    queue->first = packet;
    queue->count++;
}

struct packet *packet_queue_take(struct packet_queue *queue)
{
    struct packet *packet = queue->first;
    if (packet) {
        queue->first = packet->next;
        queue->count--;
        packet->next = NULL;
    }
    return packet;
}

void packet_queue_clear(struct packet_queue *queue)
{
    for (struct packet *packet; (packet = packet_queue_take(queue));)
        packet_free(packet);
}

uint32_t checksum_add(uint32_t sum, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint64_t total = sum;
    for (; size >= 2; size -= 2, bytes += 2)
        total += (uint32_t)(bytes[0] << 8 | bytes[1]);
    if (size > 0)
        total += (uint32_t)(bytes[0] << 8);
    while (total >> 32)
        total = (total & 0xFFFFFFFF) + (total >> 32);
    return (uint32_t)total;
}

uint16_t checksum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

uint32_t checksum_start(uint32_t source, uint32_t target, uint8_t protocol, size_t size)
{
    uint64_t sum = (uint64_t)(source >> 16) + (source & 0xFFFF) + (target >> 16) +
                   (target & 0xFFFF) + protocol + size;
    return (uint32_t)sum;
}
