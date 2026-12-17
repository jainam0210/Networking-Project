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
#include <openssl/evp.h>
#include <stdarg.h>

#include "sham.h"

#define SERVER_BUFFER_SIZE 16384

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
    fprintf(stderr, "Usage: %s <port> [--chat] [loss_rate]\n", prog_name);
}

void print_md5_and_cleanup(const char *filename) {
    FILE *file = fopen(filename, "rb");
    if (!file) {
        perror("MD5: Could not open file for reading");
        return;
    }
    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    const EVP_MD *md = EVP_get_digestbyname("MD5");
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len;
    char buffer[1024];
    int bytes;
    EVP_DigestInit_ex(mdctx, md, NULL);
    while ((bytes = fread(buffer, 1, 1024, file)) != 0) {
        EVP_DigestUpdate(mdctx, buffer, bytes);
    }
    EVP_DigestFinal_ex(mdctx, digest, &digest_len);
    EVP_MD_CTX_free(mdctx);
    fclose(file);
    printf("MD5: ");
    for (unsigned int i = 0; i < digest_len; i++) {
        printf("%02x", digest[i]);
    }
    printf("\n");
}

int handle_file_transfer(int sockfd, struct sockaddr_in *client_addr, socklen_t client_len, uint32_t initial_ack, float loss_rate) {
    FILE *output_file = NULL;
    char output_filename[256] = {0};
    uint32_t expected_seq_num = initial_ack;
    int filename_received = 0;

    while (1) {
        struct sham_packet packet;
        ssize_t n = recvfrom(sockfd, &packet, sizeof(packet), 0, (struct sockaddr*)client_addr, &client_len);
        if (n <= 0) {
            if (output_file) fclose(output_file);
            perror("recvfrom in file transfer failed");
            return 0; 
        }

        if (packet.header.flags & FIN) {
            log_event("RCV FIN SEQ=%u", packet.header.seq_num);
            if (output_file) {
                fclose(output_file);
                output_file = NULL;
                print_md5_and_cleanup(output_filename);
            }
            
            struct sham_packet fin_ack_packet = {0};
            fin_ack_packet.header.flags = ACK;
            fin_ack_packet.header.ack_num = packet.header.seq_num + 1;
            sendto(sockfd, &fin_ack_packet, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);
            log_event("SND ACK FOR FIN");

            struct sham_packet my_fin_packet = {0};
            my_fin_packet.header.flags = FIN;
            my_fin_packet.header.seq_num = 8500;
            sendto(sockfd, &my_fin_packet, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);
            log_event("SND FIN SEQ=%u", my_fin_packet.header.seq_num);
            
            struct sham_packet final_ack;
            recvfrom(sockfd, &final_ack, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, &client_len);
            log_event("RCV ACK=%u", final_ack.header.ack_num);

            printf("Connection closed gracefully. Server shutting down.\n");
            return 1;
        }

        if (((float)rand() / RAND_MAX) < loss_rate) {
            log_event("DROP DATA SEQ=%u", packet.header.seq_num);
            continue;
        }

        ssize_t data_len = n - sizeof(struct sham_header);
        log_event("RCV DATA SEQ=%u LEN=%zd", packet.header.seq_num, data_len);

        if (!filename_received) {
            strncpy(output_filename, packet.data, sizeof(output_filename) - 1);
            output_filename[sizeof(output_filename) - 1] = '\0';
            output_file = fopen(output_filename, "wb");
            if (!output_file) {
                perror("Failed to create output file");
                return 0;
            }
            filename_received = 1;
            expected_seq_num = packet.header.seq_num + data_len;
        } else {
            if (packet.header.seq_num == expected_seq_num) {
                fwrite(packet.data, 1, data_len, output_file);
                fflush(output_file);
                expected_seq_num += data_len;
            }
        }

        struct sham_packet ack_packet = {0};
        ack_packet.header.flags = ACK;
        ack_packet.header.ack_num = expected_seq_num;
        ack_packet.header.window_size = SERVER_BUFFER_SIZE;
        sendto(sockfd, &ack_packet, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);
        log_event("SND ACK=%u WIN=%u", ack_packet.header.ack_num, ack_packet.header.window_size);
    }
    
    if (output_file) fclose(output_file);
    return 0;
}

int handle_chat(int sockfd, struct sockaddr_in *client_addr, socklen_t client_len, float loss_rate) {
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
                printf("Server operator initiated termination...\n");
                struct sham_packet fin_packet = {0};
                fin_packet.header.flags = FIN;
                fin_packet.header.seq_num = 9000;
                log_event("SND FIN SEQ=%u", fin_packet.header.seq_num);
                sendto(sockfd, &fin_packet, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);
                
                struct sham_packet client_response;
                recvfrom(sockfd, &client_response, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, &client_len);
                log_event("RCV ACK FOR FIN");

                recvfrom(sockfd, &client_response, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, &client_len);
                log_event("RCV FIN SEQ=%u", client_response.header.seq_num);

                struct sham_packet final_ack = {0};
                final_ack.header.flags = ACK;
                final_ack.header.ack_num = client_response.header.seq_num + 1;
                log_event("SND ACK=%u WIN=0", final_ack.header.ack_num);
                sendto(sockfd, &final_ack, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);

                printf("Connection closed. Returning to listen mode.\n");
                return 0; // Return 0 to keep the server running
            }
            struct sham_packet chat_packet = {0};
            memcpy(chat_packet.data, buffer, len + 1);
            log_event("SND DATA SEQ=0 LEN=%zd", len + 1);
            sendto(sockfd, &chat_packet, sizeof(struct sham_header) + len + 1, 0, (struct sockaddr*)client_addr, client_len);
        }

        if (FD_ISSET(sockfd, &read_fds)) {
            struct sham_packet packet;
            ssize_t n = recvfrom(sockfd, &packet, sizeof(packet), 0, (struct sockaddr*)client_addr, &client_len);
            if (n > 0 && (packet.header.flags & FIN)) {
                printf("Client initiated termination.\n");
                log_event("RCV FIN SEQ=%u", packet.header.seq_num);

                struct sham_packet fin_ack = {0};
                fin_ack.header.flags = ACK;
                fin_ack.header.ack_num = packet.header.seq_num + 1;
                log_event("SND ACK=%u WIN=0", fin_ack.header.ack_num);
                sendto(sockfd, &fin_ack, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);

                struct sham_packet my_fin = {0};
                my_fin.header.flags = FIN;
                my_fin.header.seq_num = 9001;
                log_event("SND FIN SEQ=%u", my_fin.header.seq_num);
                sendto(sockfd, &my_fin, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, client_len);
                
                recvfrom(sockfd, &packet, sizeof(struct sham_header), 0, (struct sockaddr*)client_addr, &client_len);
                log_event("RCV ACK=%u", packet.header.ack_num);
                
                printf("Connection closed. Returning to listen mode.\n");
                return 0; // Return 0 to keep the server running
            }
            
            log_event("RCV DATA SEQ=0 LEN=%zd", n);
            if (((float)rand() / RAND_MAX) < loss_rate) {
                log_event("DROP DATA SEQ=0");
                continue;
            }
            if (n > 0) printf("Client: %s", packet.data);
        }
    }
    return 0;
}

int main(int argc, char *argv[]) {
    if (getenv("RUDP_LOG") != NULL && strcmp(getenv("RUDP_LOG"), "1") == 0) {
        log_file = fopen("server_log.txt", "w");
    }

    if (argc < 2) { print_usage(argv[0]); return 1; }
    int port = atoi(argv[1]);
    int chat_mode = 0;
    float loss_rate = 0.0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--chat") == 0) chat_mode = 1;
        else loss_rate = atof(argv[i]);
    }
    
    int sockfd;
    struct sockaddr_in server_addr, client_addr;
    socklen_t client_len = sizeof(client_addr);
    if ((sockfd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) { perror("socket"); exit(EXIT_FAILURE); }
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);
    if (bind(sockfd, (const struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) { perror("bind"); close(sockfd); exit(EXIT_FAILURE); }
    srand(time(NULL));

    int shutdown_signal = 0;
    while (!shutdown_signal) {
        printf("\nWaiting for a new connection...\n");
        struct sham_packet syn_packet;
        
        ssize_t n = recvfrom(sockfd, &syn_packet, sizeof(struct sham_header), 0, (struct sockaddr *)&client_addr, &client_len);
        if (n <= 0) {
            perror("Main recvfrom failed, socket may be in an error state");
            break;
        }
        
        if (syn_packet.header.flags & SYN) {
            log_event("RCV SYN SEQ=%u", syn_packet.header.seq_num);
            struct sham_packet syn_ack_packet = {0};
            uint32_t server_seq = rand() % 10000;
            syn_ack_packet.header.seq_num = server_seq;
            syn_ack_packet.header.ack_num = syn_packet.header.seq_num + 1;
            syn_ack_packet.header.flags = SYN | ACK;
            syn_ack_packet.header.window_size = SERVER_BUFFER_SIZE;
            sendto(sockfd, &syn_ack_packet, sizeof(struct sham_header), 0, (const struct sockaddr *)&client_addr, client_len);
            log_event("SND SYN-ACK SEQ=%u ACK=%u", server_seq, syn_ack_packet.header.ack_num);
            
            struct sham_packet final_ack_packet;
            recvfrom(sockfd, &final_ack_packet, sizeof(struct sham_header), 0, (struct sockaddr *)&client_addr, &client_len);
            
            if ((final_ack_packet.header.flags & ACK)) {
                 log_event("RCV ACK FOR SYN");

                 char client_ip[INET_ADDRSTRLEN];
                 inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, INET_ADDRSTRLEN);
                 int client_port = ntohs(client_addr.sin_port);
                 printf("\nConnection established with client at %s:%d\n", client_ip, client_port);
                 printf("Mode: %s\n", chat_mode ? "Chat" : "File Transfer");
                 printf("Simulated Loss Rate: %.2f%%\n", loss_rate * 100);

                 if (chat_mode) {
                    shutdown_signal = handle_chat(sockfd, &client_addr, client_len, loss_rate);
                 } else {
                    shutdown_signal = handle_file_transfer(sockfd, &client_addr, client_len, final_ack_packet.header.seq_num, loss_rate);
                 }
            }
        }
    }
    
    printf("Server shutting down.\n");
    if (log_file) fclose(log_file);
    close(sockfd);
    return 0;
}
