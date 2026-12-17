#ifndef SHAM_H
#define SHAM_H

#include <stdint.h> // Required for fixed-width integer types like uint32_t

// --- S.H.A.M. Control Flags ---
#define SYN 0x1 // Synchronise: Initiates a connection
#define ACK 0x2 // Acknowledge: Confirms receipt
#define FIN 0x4 // Finish: Terminates a connection

// --- S.H.A.M. Packet Structure ---
struct sham_header {
    uint32_t seq_num;     // Sequence Number
    uint32_t ack_num;     // Acknowledgment Number
    uint16_t flags;       // Control flags (SYN, ACK, FIN)
    uint16_t window_size; // Flow control window size
};

#define DATA_PAYLOAD_SIZE 1024

struct sham_packet {
    struct sham_header header;
    char data[DATA_PAYLOAD_SIZE];
};

#endif // SHAM_H
