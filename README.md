# S.H.A.M.: UDP File Transfer and Terminal Chat

A foundational C socket programming project developed during the **Monsoon 2025 semester at IIIT Hyderabad**. This first networking project explores how an application can build connection signaling and basic file delivery mechanisms over UDP.

The implementation provides client-to-server file upload and bidirectional terminal chat. Its custom S.H.A.M. packet format adds sequence numbers, acknowledgments, control flags, and an advertised receive window to UDP datagrams. These are educational, TCP-inspired mechanisms; the transport remains UDP.

## Motivation and problem

UDP preserves datagram boundaries but does not provide application-level delivery acknowledgments, ordering, retransmission, or connection state. This project explores those responsibilities directly: splitting a file into packets, tracking acknowledged bytes, rejecting out-of-order file data, and exchanging connection control messages. Chat mode additionally demonstrates monitoring terminal input and a socket together.

## Existing features

- Upload `original_file.txt` from the client as `received_file.txt` on the server; both names are hardcoded.
- Send file payloads of up to 1,024 bytes with cumulative acknowledgments and timeout-driven resend attempts.
- Exchange terminal messages in both directions using `select()`.
- Simulate receive-side data loss with a configurable probability.
- Exchange SYN/ACK/FIN control messages for logical session setup and teardown.
- Optionally write timestamped protocol events with `RUDP_LOG=1`.
- Print an MD5 digest of the received file using OpenSSL EVP. This is a local digest, not an end-to-end integrity check.

## Architecture and communication workflow

Both programs use IPv4 UDP sockets (`AF_INET`, `SOCK_DGRAM`) and `sendto()` / `recvfrom()`. The server binds to `INADDR_ANY` on the supplied port. The client supplies the server's IPv4 address and port; its local port is assigned implicitly. There is no TCP `listen()` / `accept()` or socket `connect()` call.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server (bound UDP socket)
    C->>S: SYN, client sequence
    S->>C: SYN | ACK, server sequence, window=16384
    C->>S: ACK
    Note over C,S: Both endpoints must select the same mode
    alt File upload
        C->>S: Destination filename, including NUL
        S->>C: Cumulative ACK, window=16384
        C->>S: File datagrams with byte sequence numbers
        S->>C: ACK for next expected byte
        Note over C,S: Client rewinds to last ACK after receive timeout
    else Terminal chat
        C->>S: Text datagram
        S->>C: Text datagram
        Note over C,S: Chat data has no ACK or retransmission
    end
    C->>S: FIN (either peer may initiate in chat)
    S->>C: ACK
    S->>C: FIN
    C->>S: ACK
```

The server handles one session at a time. A completed file transfer shuts it down; a closed chat session returns it to waiting for another client. Each client handles one session and exits.

### File transfer

The filename is the first data payload. Subsequent payloads contain raw file bytes. Sequence numbers count payload bytes, including the filename's terminating NUL; data starts at the client's initial sequence number plus one.

The client sends while outstanding bytes are below the advertised window, then receives ACKs. The server writes only the next expected file segment, discards other file segments, and ACKs the next expected byte. A 500 ms receive timeout causes the client to seek back to the last acknowledged file position and resend from there. This resembles a simplified Go-Back-N approach, with important recovery limitations below.

The server always advertises 16,384 bytes. The client reads window updates, but the server does not implement a dynamically managed receive buffer. The pre-send window check can also allow a whole packet to exceed the remaining window space.

### Chat and connection control

Both chat endpoints use `select()` to wait for standard input or incoming datagrams. Text is NUL-terminated, with a zeroed header; chat sequence numbers remain zero. Enter `/quit` to initiate FIN/ACK/FIN/ACK termination. Chat messages have no sequencing, acknowledgments, or retransmission.

The initial sequence numbers are selected using `rand() % 10000`. The client initially sets a one-second receive timeout, changes it to 500 ms for file transfer, and disables it for chat. The server uses blocking receives. Setup and teardown exchanges have no retry state machine and only limited validation.

## Protocol format

`sham.h` defines a header followed by up to 1,024 payload bytes:

| Field | C type | Purpose |
| --- | --- | --- |
| `seq_num` | `uint32_t` | Sequence number; byte offset progression for file data |
| `ack_num` | `uint32_t` | Next expected sequence number |
| `flags` | `uint16_t` | Bitmask: `SYN=0x1`, `ACK=0x2`, `FIN=0x4` |
| `window_size` | `uint16_t` | Advertised receive window in bytes |

Control datagrams send `sizeof(struct sham_header)` bytes. Data datagrams append only their actual payload; payload length is inferred from the received datagram length. There is no explicit length, mode, version, or checksum field.

The programs send native C structure memory directly. Header fields are not serialized into network byte order, and structure layout is ABI-dependent. Compatible host byte order and layout are therefore required. Socket ports separately use `htons()` / `ntohs()`.

## Networking concepts demonstrated

- Connectionless UDP transport versus application-maintained session state.
- IPv4 addressing, port binding, and datagram boundaries.
- Byte sequence numbers, cumulative ACKs, in-order delivery, and duplicate/out-of-order rejection for file data.
- Receive timeouts and retransmission attempts under simulated data loss.
- Basic window-based sender pacing, distinct from congestion control.
- I/O multiplexing with `select()` and explicit connection signaling.

## Repository structure

```text
client.c    Client setup, file sender, chat, and logging
server.c    Bound UDP server, file receiver, chat, and MD5 output
sham.h      Shared packet structures and control flags
Makefile    GCC build and cleanup targets
README.md   Project documentation
```

## Build and run

Prerequisites: a POSIX environment such as Linux, GCC, Make, and OpenSSL development headers/libraries (`openssl/evp.h` and `libcrypto`). The Makefile builds with `-Wall -Wextra -g` and links `-lcrypto`.

```bash
make
```

For file transfer, create an input file in the client's working directory:

```bash
printf 'Hello over UDP!\n' > original_file.txt
```

Start the server in one terminal, then the client in another:

```bash
# Server
./server 9000

# Client
./client 127.0.0.1 9000
```

The output file is written relative to the server's working directory and overwrites an existing file of that name. Restart the server for another completed upload. For separate machines, replace `127.0.0.1` with the server's reachable IPv4 address and allow the chosen UDP port.

For chat, start both endpoints in chat mode:

```bash
# Server
./server 9000 --chat

# Client
./client 127.0.0.1 9000 --chat
```

To enable logging and simulated receive-side loss:

```bash
# File transfer: server discards approximately 10% of incoming data packets
RUDP_LOG=1 ./server 9000 0.1
RUDP_LOG=1 ./client 127.0.0.1 9000

# Chat: each endpoint discards approximately 10% of incoming chat data
RUDP_LOG=1 ./server 9000 --chat 0.1
RUDP_LOG=1 ./client 127.0.0.1 9000 --chat 0.1
```

Loss values represent probabilities between 0 and 1, although argument ranges are not validated. The client's file-mode loss argument is parsed and printed but does not drop file packets or ACKs. Loss simulation skips data after receipt; it does not simulate network-wide loss of handshake, ACK, or FIN packets.

Logs are written to `server_log.txt` and `client_log.txt`, overwriting previous logs. `make clean` removes executables, object files, editor backups, and both logs; it leaves input/output data files.

### Example output

No captured sample outputs are included in the repository. These representative client messages are taken from the source, rather than a recorded execution:

```text
Connection Established!
Mode: File Transfer
Connecting to Server: 127.0.0.1:9000
Simulated Loss Rate: 0.00%
File transfer complete. Closing connection.
Client shutting down.
```

The server prints `MD5: <digest>` when closing a received file. The client does not send a reference digest or compare hashes automatically.

## Known limitations and error handling

- File recovery assumes the filename was received correctly. It is not retransmitted as filename metadata on timeout; loss of that first packet can cause file data to be interpreted as a filename or prevent completion.
- Handshake and teardown receive results, flags, ACK values, and sender identity are insufficiently validated. Control packet loss can hang the server or chat teardown; the client may proceed after a failed handshake receive.
- Incoming datagram sizes and string termination are not adequately checked. Terminal EOF/read errors are also not handled safely. The server trusts the received output path and can overwrite files.
- Chat delivery is best-effort. File transfer has no out-of-order buffering, selective ACKs, adaptive timeout, congestion control, or sequence-wrap handling.
- Native structure transmission limits portability. There is no authentication, encryption, or application checksum verification; the printed MD5 is not a security mechanism.
- Socket creation, server binding, some socket options, file opening, `select()`, and some receives report errors with `perror()`. Many send, receive, file-I/O, and OpenSSL return values remain unchecked; timeout handling treats any nonpositive file ACK receive as a timeout.
- Modes must be configured consistently at both endpoints. There is no concurrent client handling or mode negotiation.
- The Makefile does not list `sham.h` as a target prerequisite; after a header change, use a clean rebuild.


