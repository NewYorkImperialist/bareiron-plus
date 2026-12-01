#ifndef H_TOOLS
#define H_TOOLS

#include <unistd.h>

#include "globals.h"

static inline int mod_abs (int a, int b) {
  return ((a % b) + b) % b;
}
static inline int div_floor (int a, int b) {
  return a % b < 0 ? (a - b) / b : a / b;
}

extern uint64_t total_bytes_received;
extern uint64_t recv_limit;
extern uint8_t recv_overread;
ssize_t recv_all (int client_fd, void *buf, size_t n, uint8_t require_first);
ssize_t send_all (int client_fd, const void *buf, ssize_t len);
void flush_send ();
void discard_send (int client_fd);
ssize_t peek_recv (int client_fd, void *buf, size_t n);
void clearOwnerAuth (int client_fd);
int isFramed (int client_fd);
void setFramed (int client_fd, int on);
void sendCompressedPacket (int client_fd, const uint8_t *data, int data_len, int uncompressed_len);
void setTrusted (int fd, int on);
int isTrusted (int fd);
int isTrustedProxy (int client_fd);
int nameInList (const char *list, const char *name);
void discard_all (int client_fd, size_t remaining, uint8_t require_first);
void closeClientSocket (int client_fd, int reset);
void shutdownClient (int client_fd);
void flush_all_out (void);
// Broadcast one set of packets to many players (see tools.c)
void bcastStart (void);
void bcastAdd (int client_fd);
void bcastEnd (void);

ssize_t writeByte (int client_fd, uint8_t byte);
ssize_t writeUint16 (int client_fd, uint16_t num);
ssize_t writeUint32 (int client_fd, uint32_t num);
ssize_t writeUint64 (int client_fd, uint64_t num);
ssize_t writeFloat (int client_fd, float num);
ssize_t writeDouble (int client_fd, double num);

uint8_t readByte (int client_fd);
uint16_t readUint16 (int client_fd);
int16_t readInt16 (int client_fd);
uint32_t readUint32 (int client_fd);
uint64_t readUint64 (int client_fd);
int64_t readInt64 (int client_fd);
float readFloat (int client_fd);
double readDouble (int client_fd);

ssize_t readLengthPrefixedData (int client_fd);
void readString (int client_fd);
void readStringN (int client_fd, uint32_t max_length);

uint32_t fast_rand ();
uint64_t splitmix64 (uint64_t state);
#ifdef ESP_PLATFORM
// Why the board last restarted (main.c)
const char *resetReasonName (void);
#endif

#ifdef ESP_PLATFORM
  #include "esp_timer.h"
  #define get_program_time esp_timer_get_time
#else
  int64_t get_program_time ();
#endif

// Virtual fds, BCAST_FD and the VM link (mux.c)
#include "mux.h"

#endif
