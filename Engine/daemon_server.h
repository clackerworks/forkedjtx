#ifndef FORKEDJTX_DAEMON_SERVER_H_
#define FORKEDJTX_DAEMON_SERVER_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "Engine/forkedjtx_engine.h"

#define DAEMON_MAX_CLIENTS   64
#define DAEMON_EVENT_Q_CAP   512
#define DAEMON_MAX_LINE_LEN  16384

typedef struct {
  char * data;
  size_t len;
  size_t cap;
} cbuf_t;

typedef struct {
  int fd;
  bool events_subscribed;
  bool spectrum_subscribed;
  cbuf_t rx;
  cbuf_t tx;
} daemon_client_t;

typedef struct {
  bool is_spectrum;
  char * line;
} daemon_event_t;

typedef void (*daemon_log_cb)(void * ctx, char const * msg);

typedef struct {
  forkedjtx_engine_t * engine;
  char socket_path[108];
  int listen_fd;
  int wakeup_fd;
  atomic_bool stop_requested;

  daemon_client_t clients[DAEMON_MAX_CLIENTS];
  size_t client_count;

  pthread_mutex_t out_mu;
  daemon_event_t out_ring[DAEMON_EVENT_Q_CAP];
  size_t out_head;
  size_t out_count;

  daemon_log_cb on_log;
  void * log_ctx;
} daemon_server_t;

void daemon_init(daemon_server_t * d, forkedjtx_engine_t * engine);
void daemon_destroy(daemon_server_t * d);
void daemon_set_log_cb(daemon_server_t * d, daemon_log_cb cb, void * ctx);

bool daemon_listen(daemon_server_t * d, char const * socket_path);
void daemon_run(daemon_server_t * d);
void daemon_request_stop(daemon_server_t * d);
void daemon_close(daemon_server_t * d);

#endif
