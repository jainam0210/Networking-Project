#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/select.h>
#include <fcntl.h>
#include <stdarg.h>

#include "sham.h"

#define RTO_MS 500

// --- Integrated Logger ---
FILE *log_file = NULL;

static void log_event(const char *format, ...) {
    if (!log_file) return;
    char time_buffer[30];
    struct timeval tv;
    gettimeofday(&tv, NULL);
    strftime(time_buffer, 30, "%Y-%m-%d %H:%M:%S", localtime(&tv.tv_sec));
    fprintf(log_file, "[%s.%06ld] [LOG] ", time_buffer, tv.tv_usec);
    va_list args;
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    fprintf(log_file, "\n");
    fflush(log_file);
}
// --- End Integrated Logger ---

void print_usage(const char *prog_name) {
    fprintf(stderr, "Usage:\n");
    fprintf(stderr, "  File Transfer: %s <server_ip> <server_port> [loss_rate]\n", prog_name);
    fprintf(stderr, "  Chat Mode:     %s <server_ip> <server_port> --chat [loss_rate]\n", prog_name);
}

void handle_chat(int sockfd, struct sockaddr_in *server_addr, float loss_rate) {
    fd_set read_fds;
    char buffer[DATA_PAYLOAD_SIZE];
    printf("Chat session started. Type '/quit' to exit.\n");

    while (1) {
        FD_ZERO(&read_fds);
        FD_SET(STDIN_FILENO, &read_fds);
        FD_SET(sockfd, &read_fds);

        int max_fd = (STDIN_FILENO > sockfd) ? STDIN_FILENO : sockfd;
        if (select(max_fd + 1, &read_fds, NULL, NULL, NULL) < 0) { perror("select"); break; }

        if (FD_ISSET(STDIN_FILENO, &read_fds)) {
            ssize_t len = read(STDIN_FILENO, buffer, sizeof(buffer) - 1);
            buffer[len] = '\0';
            if (strncmp(buffer, "/quit", 5) == 0) {
                printf("Client initiating termination...\n");
                struct sham_packet fin_packet = {0};
                fin_packet.header.flags = FIN;
                fin_packet.header.seq_num = 8000;
                log_event("SND FIN SEQ=%u", fin_packet.header.seq_num);
                sendto(sockfd, &fin_packet, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
                
                struct sham_packet server_response;
                recvfrom(sockfd, &server_response, sizeof(struct sham_header), 0, NULL, NULL);
                log_event("RCV ACK FOR FIN");
                
                recvfrom(sockfd, &server_response, sizeof(struct sham_header), 0, NULL, NULL);
                log_event("RCV FIN SEQ=%u", server_response.header.seq_num);

                struct sham_packet final_ack = {0};
                final_ack.header.flags = ACK;
                final_ack.header.ack_num = server_response.header.seq_num + 1;
                log_event("SND ACK=%u WIN=0", final_ack.header.ack_num);
                sendto(sockfd, &final_ack, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
                
                printf("Connection closed.\n");
                break;
            }
            struct sham_packet chat_packet = {0};
            memcpy(chat_packet.data, buffer, len + 1);
            log_event("SND DATA SEQ=0 LEN=%zd", len + 1);
            sendto(sockfd, &chat_packet, sizeof(struct sham_header) + len + 1, 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
        }

        if (FD_ISSET(sockfd, &read_fds)) {
            struct sham_packet packet;
            ssize_t n = recvfrom(sockfd, &packet, sizeof(packet), 0, NULL, NULL);
            if (n > 0 && (packet.header.flags & FIN)) {
                printf("Server initiated termination.\n");
                log_event("RCV FIN SEQ=%u", packet.header.seq_num);

                struct sham_packet fin_ack = {0};
                fin_ack.header.flags = ACK;
                fin_ack.header.ack_num = packet.header.seq_num + 1;
                log_event("SND ACK=%u WIN=0", fin_ack.header.ack_num);
                sendto(sockfd, &fin_ack, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));

                struct sham_packet my_fin = {0};
                my_fin.header.flags = FIN;
                my_fin.header.seq_num = 8001;
                log_event("SND FIN SEQ=%u", my_fin.header.seq_num);
                sendto(sockfd, &my_fin, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
                
                recvfrom(sockfd, &packet, sizeof(struct sham_header), 0, NULL, NULL);
                log_event("RCV ACK=%u", packet.header.ack_num);
                
                printf("Connection closed.\n");
                break;
            }

            log_event("RCV DATA SEQ=0 LEN=%zd", n);
            if (((float)rand() / RAND_MAX) < loss_rate) { 
                log_event("DROP DATA SEQ=0");
                continue; 
            }
            if (n > 0) printf("Server: %s", packet.data);
        }
    }
}

void handle_file_transfer(int sockfd, struct sockaddr_in *server_addr, uint32_t base_seq, uint16_t receiver_window_size, const char *input_filename, const char *output_filename) {
    FILE *input_file = fopen(input_filename, "rb");
    if (!input_file) {
        perror("Error opening input file");
        return;
    }

    fseek(input_file, 0, SEEK_END);
    long file_size = ftell(input_file);
    fseek(input_file, 0, SEEK_SET);

    uint32_t next_seq_num = base_seq;
    uint32_t last_ack_num = base_seq;
    int file_eof = 0;

    struct sham_packet name_packet = {0};
    name_packet.header.seq_num = next_seq_num;
    ssize_t name_len = strlen(output_filename) + 1;
    strncpy(name_packet.data, output_filename, name_len);
    sendto(sockfd, &name_packet, sizeof(struct sham_header) + name_len, 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
    log_event("SND DATA SEQ=%u LEN=%zd", next_seq_num, name_len);
    next_seq_num += name_len;

    while (1) {
        while (!file_eof && (next_seq_num - last_ack_num) < receiver_window_size) {
            char buffer[DATA_PAYLOAD_SIZE];
            ssize_t bytes_read = fread(buffer, 1, DATA_PAYLOAD_SIZE, input_file);
            if (bytes_read > 0) {
                struct sham_packet data_packet = {0};
                data_packet.header.seq_num = next_seq_num;
                memcpy(data_packet.data, buffer, bytes_read);
                sendto(sockfd, &data_packet, sizeof(struct sham_header) + bytes_read, 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
                log_event("SND DATA SEQ=%u LEN=%zd", next_seq_num, bytes_read);
                next_seq_num += bytes_read;
            }
            if (feof(input_file)) {
                file_eof = 1;
                break;
            }
        }

        if (file_eof && last_ack_num >= (base_seq + name_len + file_size)) {
            break;
        }

        struct sham_packet ack_pack;
        ssize_t n = recvfrom(sockfd, &ack_pack, sizeof(ack_pack), 0, NULL, NULL);

        if (n > 0) {
            if (ack_pack.header.flags & ACK) {
                log_event("RCV ACK=%u", ack_pack.header.ack_num);
                if (ack_pack.header.ack_num > last_ack_num) {
                    last_ack_num = ack_pack.header.ack_num;
                }
                if (ack_pack.header.window_size != receiver_window_size) {
                    log_event("FLOW WIN UPDATE=%u", ack_pack.header.window_size);
                    receiver_window_size = ack_pack.header.window_size;
                }
            }
        } else {
            log_event("TIMEOUT SEQ=%u", last_ack_num);
            log_event("RETX DATA SEQ=%u LEN=%d", last_ack_num, 0); 
            long file_pos = (last_ack_num - base_seq - name_len);
            if (file_pos < 0) file_pos = 0;
            if (file_pos > file_size) file_pos = file_size;
            fseek(input_file, file_pos, SEEK_SET);
            next_seq_num = last_ack_num;
            file_eof = (file_pos >= file_size);
        }
    }
    fclose(input_file);

    printf("File transfer complete. Closing connection.\n");

    struct sham_packet fin_packet = {0};
    fin_packet.header.flags = FIN;
    fin_packet.header.seq_num = next_seq_num;
    sendto(sockfd, &fin_packet, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
    log_event("SND FIN SEQ=%u", fin_packet.header.seq_num);

    struct sham_packet server_ack;
    recvfrom(sockfd, &server_ack, sizeof(server_ack), 0, NULL, NULL);
    log_event("RCV ACK FOR FIN");

    struct sham_packet server_fin;
    recvfrom(sockfd, &server_fin, sizeof(server_fin), 0, NULL, NULL);
    log_event("RCV FIN SEQ=%u", server_fin.header.seq_num);
    
    if (server_fin.header.flags & FIN) {
        struct sham_packet final_ack = {0};
        final_ack.header.flags = ACK;
        final_ack.header.ack_num = server_fin.header.seq_num + 1;
        sendto(sockfd, &final_ack, sizeof(struct sham_header), 0, (struct sockaddr*)server_addr, sizeof(*server_addr));
        log_event("SND ACK=%u WIN=%d", final_ack.header.ack_num, 0);
    }
}

int main(int argc, char *argv[]) {
    if (getenv("RUDP_LOG") != NULL && strcmp(getenv("RUDP_LOG"), "1") == 0) {
        log_file = fopen("client_log.txt", "w");
    }

    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }
    const char *server_ip = argv[1];
    int server_port = atoi(argv[2]);
    float loss_rate = 0.0;
    
    int chat_mode = 0;
    if (argc > 3 && strcmp(argv[3], "--chat") == 0) {
        chat_mode = 1;
        if (argc > 4) loss_rate = atof(argv[4]);
    } else if (argc > 3) {
        loss_rate = atof(argv[3]);
    }
    
    const char *input_filename = "original_file.txt";
    const char *output_filename = "received_file.txt";

    int sockfd;
    struct sockaddr_in server_addr;
    if ((sockfd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        perror("socket");
        exit(EXIT_FAILURE);
    }
    
    struct timeval tv;
    tv.tv_sec = 1; // Use a 1-second timeout for handshake and chat
    tv.tv_usec = 0;
    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        perror("setsockopt");
        exit(EXIT_FAILURE);
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(server_port);
    inet_pton(AF_INET, server_ip, &server_addr.sin_addr);

    srand(time(NULL));
    uint32_t client_seq = rand() % 10000;
    
    struct sham_packet syn_packet = {0};
    syn_packet.header.seq_num = client_seq;
    syn_packet.header.flags = SYN;
    sendto(sockfd, &syn_packet, sizeof(struct sham_header), 0, (struct sockaddr*)&server_addr, sizeof(server_addr));
    log_event("SND SYN SEQ=%u", client_seq);

    struct sham_packet syn_ack_packet;
    recvfrom(sockfd, &syn_ack_packet, sizeof(struct sham_header), 0, NULL, NULL);
    log_event("RCV SYN-ACK SEQ=%u ACK=%u", syn_ack_packet.header.seq_num, syn_ack_packet.header.ack_num);

    uint16_t receiver_window_size = syn_ack_packet.header.window_size;
    log_event("FLOW WIN UPDATE=%u", receiver_window_size);
    
    struct sham_packet final_ack_packet = {0};
    uint32_t base_seq = client_seq + 1;
    final_ack_packet.header.seq_num = base_seq;
    final_ack_packet.header.ack_num = syn_ack_packet.header.seq_num + 1;
    final_ack_packet.header.flags = ACK;
    sendto(sockfd, &final_ack_packet, sizeof(struct sham_header), 0, (struct sockaddr*)&server_addr, sizeof(server_addr));
    log_event("RCV ACK FOR SYN");
    
    // Set a different timeout for the actual data transfer phase
    if (!chat_mode) {
        tv.tv_sec = 0;
        tv.tv_usec = RTO_MS * 1000;
        if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
            perror("setsockopt data transfer");
        }
    } else {
        // For chat, we need a non-blocking way to check for stdin and socket
        // so we remove the socket timeout
        tv.tv_sec = 0;
        tv.tv_usec = 0;
        if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
            perror("setsockopt chat");
        }
    }

    printf("Connection Established!\n");
    printf("Mode: %s\n", chat_mode ? "Chat" : "File Transfer");
    printf("Connecting to Server: %s:%d\n", server_ip, server_port);
    printf("Simulated Loss Rate: %.2f%%\n", loss_rate * 100);

    if (chat_mode) {
        handle_chat(sockfd, &server_addr, loss_rate);
    } else {
        handle_file_transfer(sockfd, &server_addr, base_seq, receiver_window_size, input_filename, output_filename);
    }
    
    printf("Client shutting down.\n");
    if (log_file) fclose(log_file);
    close(sockfd);
    return 0;
}
