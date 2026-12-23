#include "audio_pipe.hpp"

#include <cassert>
#include <iostream>

/* discard incoming text messages over the socket that are longer than this */
#define MAX_RECV_BUF_SIZE (65 * 1024 * 10)
#define RECV_BUF_REALLOC_SIZE (8 * 1024)

using namespace deepgram;

namespace {
  static const char *requestedTcpKeepaliveSecs = std::getenv("MOD_AUDIO_FORK_TCP_KEEPALIVE_SECS");
  static int nTcpKeepaliveSecs = requestedTcpKeepaliveSecs ? ::atoi(requestedTcpKeepaliveSecs) : 55;
}

int AudioPipe::lws_callback(struct lws *wsi,
  enum lws_callback_reasons reason,
  void *user, void *in, size_t len) {

  struct AudioPipe::lws_per_vhost_data *vhd = 
    (struct AudioPipe::lws_per_vhost_data *) lws_protocol_vh_priv_get(lws_get_vhost(wsi), lws_get_protocol(wsi));

  AudioPipe ** ppAp = (AudioPipe **) user;

  switch (reason) {
    case LWS_CALLBACK_PROTOCOL_INIT:
      vhd = (struct AudioPipe::lws_per_vhost_data *) lws_protocol_vh_priv_zalloc(lws_get_vhost(wsi), lws_get_protocol(wsi), sizeof(struct AudioPipe::lws_per_vhost_data));
      vhd->context = lws_get_context(wsi);
      vhd->protocol = lws_get_protocol(wsi);
      vhd->vhost = lws_get_vhost(wsi);
      break;

    case LWS_CALLBACK_CLIENT_APPEND_HANDSHAKE_HEADER:
      {
        AudioPipe* ap = findPendingConnect(wsi);
        if (ap) {
          std::string apiKey = ap->getApiKey();
          unsigned char **p = (unsigned char **)in, *end = (*p) + len;
          char b[256];
          memset(b, 0, sizeof(b));
          if (apiKey.length() + 7 > sizeof(b)) {
            lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_APPEND_HANDSHAKE_HEADER api key too long, max %lu\n", sizeof(b) - 7);
            return -1;
          }
          strcpy(b,"Token ");
          strcpy(b + 6, apiKey.c_str());

          if (lws_add_http_header_by_token(wsi, WSI_TOKEN_HTTP_AUTHORIZATION, (unsigned char *)b, strlen(b), p, end)) return -1;
        }
      }
      break;

    case LWS_CALLBACK_EVENT_WAIT_CANCELLED:
      processPendingConnects(vhd);
      processPendingDisconnects(vhd);
      processPendingWrites(vhd);
      break;
    case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
      {
        AudioPipe* ap = findAndRemovePendingConnect(wsi);
        int rc = lws_http_client_http_response(wsi);
        lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_CONNECTION_ERROR: %s, response status %d\n", in ? (char *)in : "(null)", rc); 
        if (ap) {
          ap->m_state = LWS_CLIENT_FAILED;
          ap->m_connectFailStatus = rc;
          {
            // Deepgram names the reason in a header; lws has the response
            // headers until this callback returns.
            static const char hdr[] = "dg-error:";
            char detail[512];
            if (lws_hdr_custom_copy(wsi, detail, sizeof(detail), hdr, sizeof(hdr) - 1) > 0) {
              ap->m_connectFailDetail = detail;
            }
          }
          ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECT_FAIL, (char *) in, ap->isFinished());
          // terminal: no LWS_CALLBACK_CLIENT_CLOSED follows a failed connect, so
          // fulfill the close promise here or the reaper would block forever.
          ap->setClosed();
        }
        else {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_CONNECTION_ERROR unable to find wsi %p..\n", wsi);
        }
      }      
      break;

    case LWS_CALLBACK_CLIENT_ESTABLISHED:
      {
        AudioPipe* ap = findAndRemovePendingConnect(wsi);
        if (ap) {
          *ppAp = ap;
          ap->m_vhd = vhd;
          ap->m_state = LWS_CLIENT_CONNECTED;
          // A finish() call that arrived while still CONNECTING no-ops (nothing
          // can be buffered for sending on a not-yet-connected pipe) and records
          // the intent in m_gracefulShutdown instead. Complete it now rather
          // than silently dropping it -- otherwise the reaper's waitForClose()
          // blocks forever and this connection leaks for the rest of the
          // process's life.
          if (ap->m_gracefulShutdown) {
            ap->finish();
          }
          ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECT_SUCCESS, NULL,  ap->isFinished());
        }
        else {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_ESTABLISHED unable to find wsi %p..\n", wsi);
        }
      }      
      break;
    case LWS_CALLBACK_CLIENT_CLOSED:
      {
        AudioPipe* ap = *ppAp;
        if (!ap) {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_CLOSED unable to find wsi %p..\n", wsi);
          return 0;
        }
        if (ap->m_state == LWS_CLIENT_DISCONNECTING) {
          // closed by us

          lwsl_debug("%s socket closed by us\n", ap->m_uuid.c_str());
          ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECTION_CLOSED_GRACEFULLY, NULL,  ap->isFinished());
        }
        else if (ap->m_state == LWS_CLIENT_CONNECTED) {
          // closed by far end
          lwsl_info("%s socket closed by far end\n", ap->m_uuid.c_str());
          ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECTION_DROPPED, NULL,  ap->isFinished());
        }
        ap->m_state = LWS_CLIENT_DISCONNECTED;

        //NB: the AudioPipe is NOT deleted here. The lws service thread may not be
        //the last user of it (a media-bug thread could still hold it), so deletion
        //is deferred to the reaper, which deletes only after the media bug has been
        //removed AND this close has been signalled. We just fulfil the promise.
        //Clearing the per-wsi pointer matters: any callback lws still delivers on
        //this wsi after CLOSED must see NULL (the reaper may already have deleted
        //the pipe once setClosed unblocked it), not a dangling pointer. Matches
        //the ancestor copy.
        ap->setClosed();
        *ppAp = NULL;
      }
      break;

    case LWS_CALLBACK_CLIENT_RECEIVE:
      {
        AudioPipe* ap = *ppAp;
        if (!ap) {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE unable to find wsi %p..\n", wsi);
          return 0;
        }

        if (lws_frame_is_binary(wsi)) {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE received binary frame, discarding.\n");
          return 0;
        }

        if (lws_is_first_fragment(wsi)) {
          // allocate a buffer for the entire chunk of memory needed
          assert(nullptr == ap->m_recv_buf);
          ap->m_recv_buf_discarding = false;
          ap->m_recv_buf_len = len + lws_remaining_packet_payload(wsi);
          /* the cap was previously only enforced in the realloc branch below,
             so a message that arrives as a single frame (or whose full length
             already exceeds the cap) was malloc'd, copied and delivered whole
             -- unbounded, server-controlled. Discard up front instead. Same
             fix as the audio_fork lineage copy. */
          if (ap->m_recv_buf_len > MAX_RECV_BUF_SIZE) {
            lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE message of %zu bytes exceeds max buffer, discarding.\n", ap->m_recv_buf_len);
            ap->m_recv_buf_len = 0;
            ap->m_recv_buf_discarding = !lws_is_final_fragment(wsi);
            return 0;
          }
          ap->m_recv_buf = (uint8_t*) malloc(ap->m_recv_buf_len);
          if (nullptr == ap->m_recv_buf) {
            lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE recv buffer alloc failed, dropping message.\n");
            ap->m_recv_buf_len = 0;
            ap->m_recv_buf_discarding = !lws_is_final_fragment(wsi);
            return 0;
          }
          ap->m_recv_buf_ptr = ap->m_recv_buf;
        }

        if (ap->m_recv_buf_discarding) {
          // Already abandoned this message (oversized, or its buffer alloc
          // failed) on an earlier fragment. lws's first/final-fragment tracking
          // is per-message, not aware of that abandonment, so without this
          // check the code below would treat this continuation fragment as the
          // start of a brand-new message -- and if it happens to be the
          // message's final fragment, would deliver a truncated/garbled tail as
          // a "complete" message instead of dropping it. Keep dropping
          // fragments until the (abandoned) message actually ends.
          if (lws_is_final_fragment(wsi)) {
            ap->m_recv_buf_discarding = false;
          }
          return 0;
        }

        size_t write_offset = ap->m_recv_buf_ptr - ap->m_recv_buf;
        size_t remaining_space = ap->m_recv_buf_len - write_offset;
        if (remaining_space < len) {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE buffer realloc needed.\n");
          size_t newlen = ap->m_recv_buf_len + RECV_BUF_REALLOC_SIZE;
          if (newlen > MAX_RECV_BUF_SIZE) {
            free(ap->m_recv_buf);
            ap->m_recv_buf = ap->m_recv_buf_ptr = nullptr;
            ap->m_recv_buf_len = 0;
            ap->m_recv_buf_discarding = !lws_is_final_fragment(wsi);
            lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE max buffer exceeded, truncating message.\n");
          }
          else {
            uint8_t* grown = (uint8_t*) realloc(ap->m_recv_buf, newlen);
            if (nullptr != grown) {
              ap->m_recv_buf = grown;
              ap->m_recv_buf_len = newlen;
              ap->m_recv_buf_ptr = ap->m_recv_buf + write_offset;
            }
            else {
              // realloc failure leaves the original block valid: assigning the
              // nullptr over m_recv_buf directly would leak it and leave
              // m_recv_buf_ptr/m_recv_buf_len stale (poisoning the offset math
              // of every later fragment). Drop the message and free the old
              // buffer instead, then swallow fragments until it ends.
              lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_RECEIVE recv buffer realloc failed, dropping message.\n");
              free(ap->m_recv_buf);
              ap->m_recv_buf = ap->m_recv_buf_ptr = nullptr;
              ap->m_recv_buf_len = 0;
              ap->m_recv_buf_discarding = !lws_is_final_fragment(wsi);
            }
          }
        }

        if (nullptr != ap->m_recv_buf) {
          if (len > 0) {
            memcpy(ap->m_recv_buf_ptr, in, len);
            ap->m_recv_buf_ptr += len;
          }
          if (lws_is_final_fragment(wsi)) {
            if (nullptr != ap->m_recv_buf) {
              std::string msg((char *)ap->m_recv_buf, ap->m_recv_buf_ptr - ap->m_recv_buf);
              ap->m_callback(ap->m_uuid.c_str(), AudioPipe::MESSAGE, msg.c_str(),  ap->isFinished());
              if (nullptr != ap->m_recv_buf) free(ap->m_recv_buf);
            }
            ap->m_recv_buf = ap->m_recv_buf_ptr = nullptr;
            ap->m_recv_buf_len = 0;
          }
        }
      }
      break;

    case LWS_CALLBACK_CLIENT_WRITEABLE:
      {
        AudioPipe* ap = *ppAp;
        if (!ap) {
          lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_WRITEABLE unable to find wsi %p..\n", wsi);
          return 0;
        }

        /* With chunking on, up to minSendBytes of audio can be waiting for its
           chunk to fill when CloseStream is queued. It has to go out first:
           Deepgram stops reading at CloseStream, so the usual text-first order
           would cut the end off the last utterance. */
        if (ap->m_minSendBytes > 0) {
          bool textPending;
          {
            std::lock_guard<std::mutex> lk(ap->m_text_mutex);
            textPending = ap->m_metadata.length() > 0;
          }
          if (textPending && ap->sendBufferedAudio(wsi, 1)) {
            // one write per writeable event; the text goes next time
            lws_callback_on_writable(wsi);
            return 0;
          }
        }

        // check for text frames to send
        {
          std::lock_guard<std::mutex> lk(ap->m_text_mutex);
          if (ap->m_metadata.length() > 0) {
            /* heap buffer, not a VLA: today the only metadata payload is the
               fixed CloseStream literal, but a future caller-controlled
               metadata write would be a stack smash (the audio_fork lineage
               copy already uses a vector for its 8KB user metadata) */
            std::vector<uint8_t> buf(ap->m_metadata.length() + LWS_PRE);
            memcpy(buf.data() + LWS_PRE, ap->m_metadata.c_str(), ap->m_metadata.length());
            int n = ap->m_metadata.length();
            int m = lws_write(wsi, buf.data() + LWS_PRE, n, LWS_WRITE_TEXT);
            ap->m_metadata.clear();
            if (m < n) {
              return -1;
            }

            // there may be audio data, but only one write per writeable event
            // get it next time
            lws_callback_on_writable(wsi);

            return 0;
          }
        }

        if (ap->m_state == LWS_CLIENT_DISCONNECTING) {
          lws_close_reason(wsi, LWS_CLOSE_STATUS_NORMAL, NULL, 0);
          return -1;
        }

        // check for audio packets
        ap->sendBufferedAudio(wsi, ap->m_minSendBytes);

        return 0;
      }
      break;

    default:
      break;
  }
  return lws_callback_http_dummy(wsi, reason, user, in, len);
}


// static members
static const lws_retry_bo_t retry = {
    nullptr,   // retry_ms_table
    0,         // retry_ms_table_count
    0,         // conceal_count
    UINT16_MAX,         // secs_since_valid_ping
    UINT16_MAX,        // secs_since_valid_hangup
    0          // jitter_percent
};

std::atomic<struct lws_context*> AudioPipe::contexts[] = {
  {nullptr}, {nullptr}, {nullptr}, {nullptr}, {nullptr},
  {nullptr}, {nullptr}, {nullptr}, {nullptr}, {nullptr}
};
unsigned int AudioPipe::numContexts = 0;
std::atomic<unsigned int> AudioPipe::nchild{0};
std::mutex AudioPipe::mutex_connects;
std::mutex AudioPipe::mutex_disconnects;
std::mutex AudioPipe::mutex_writes;
std::list<AudioPipe*> AudioPipe::pendingConnects;
std::list<AudioPipe*> AudioPipe::pendingDisconnects;
std::list<AudioPipe*> AudioPipe::pendingWrites;
std::atomic<bool> AudioPipe::stopRequested{false};
std::vector<std::thread> AudioPipe::serviceThreads;


void AudioPipe::processPendingConnects(lws_per_vhost_data *vhd) {
  std::list<AudioPipe*> connects;
  {
    std::lock_guard<std::mutex> guard(mutex_connects);
    for (auto it = pendingConnects.begin(); it != pendingConnects.end(); ++it) {
      if ((*it)->m_state == LWS_CLIENT_IDLE) {
        connects.push_back(*it);
        (*it)->m_state = LWS_CLIENT_CONNECTING;
      }
    }
  }
  for (auto it = connects.begin(); it != connects.end(); ++it) {
    AudioPipe* ap = *it;
    if (!ap->connect_client(vhd)) {
      // synchronous connect failure: no wsi was created, so no CONNECTION_ERROR /
      // CLOSED callback will follow. Notify and fulfill the close promise so the
      // reaper can delete the pipe instead of blocking forever.
      lwsl_err("%s connect_client failed synchronously\n", ap->m_uuid.c_str());
      ap->m_state = LWS_CLIENT_FAILED;
      ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECT_FAIL, (char *) "connect_client failed", ap->isFinished());
      ap->setClosed();
    }
  }
}

void AudioPipe::processPendingDisconnects(lws_per_vhost_data *vhd) {
  /* Only service pipes owned by THIS thread's context. lws wsi objects are not
     thread-safe: with MOD_AUDIO_FORK_SERVICE_THREADS > 1 every context has its
     own service thread, and the only lws call that may cross threads is
     lws_cancel_service (which is how these lists get drained -- each add wakes
     the owning pipe's context). Draining another context's entries here would
     invoke lws_callback_on_writable on a wsi its own thread may be servicing
     concurrently. Entries for other contexts are left in place for their own
     thread's wakeup to process. */
  std::list<AudioPipe*> disconnects;
  {
    std::lock_guard<std::mutex> guard(mutex_disconnects);
    for (auto it = pendingDisconnects.begin(); it != pendingDisconnects.end(); ) {
      AudioPipe* ap = *it;
      if (ap->m_vhd && ap->m_vhd->context == vhd->context) {
        if (ap->m_state == LWS_CLIENT_DISCONNECTING) disconnects.push_back(ap);
        it = pendingDisconnects.erase(it);
      }
      else ++it;
    }
  }
  for (auto it = disconnects.begin(); it != disconnects.end(); ++it) {
    AudioPipe* ap = *it;
    lws_callback_on_writable(ap->m_wsi);
  }
}

void AudioPipe::processPendingWrites(lws_per_vhost_data *vhd) {
  /* per-context filtering: see processPendingDisconnects */
  std::list<AudioPipe*> writes;
  {
    std::lock_guard<std::mutex> guard(mutex_writes);
    for (auto it = pendingWrites.begin(); it != pendingWrites.end(); ) {
      AudioPipe* ap = *it;
      if (ap->m_vhd && ap->m_vhd->context == vhd->context) {
        if (ap->m_state == LWS_CLIENT_CONNECTED) writes.push_back(ap);
        it = pendingWrites.erase(it);
      }
      else ++it;
    }
  }
  for (auto it = writes.begin(); it != writes.end(); ++it) {
    AudioPipe* ap = *it;
    lws_callback_on_writable(ap->m_wsi);
  }
}

AudioPipe* AudioPipe::findAndRemovePendingConnect(struct lws *wsi) {
  AudioPipe* ap = NULL;
  std::lock_guard<std::mutex> guard(mutex_connects);
  std::list<AudioPipe* > toRemove;

  for (auto it = pendingConnects.begin(); it != pendingConnects.end() && !ap; ++it) {
    int state = (*it)->m_state;

    /* purge only sync-failed connects, never IDLE pipes awaiting adoption
       or CONNECTING ones mid-connect_client; see the audio_fork copy for
       the full rationale (null-wsi sweep orphaned reapers forever) */
    if ((*it)->m_wsi == nullptr && state == LWS_CLIENT_FAILED)
      toRemove.push_back(*it);

    if ((state == LWS_CLIENT_CONNECTING) &&
      (*it)->m_wsi == wsi) ap = *it;
  }

  for (auto it = toRemove.begin(); it != toRemove.end(); ++it)
    pendingConnects.remove(*it);

  if (ap) {
    pendingConnects.remove(ap);
  }

  return ap;
}

AudioPipe* AudioPipe::findPendingConnect(struct lws *wsi) {
  AudioPipe* ap = NULL;
  std::lock_guard<std::mutex> guard(mutex_connects);

  for (auto it = pendingConnects.begin(); it != pendingConnects.end() && !ap; ++it) {
    int state = (*it)->m_state;
    if ((state == LWS_CLIENT_CONNECTING) &&
      (*it)->m_wsi == wsi) ap = *it;
  }
  return ap;
}

void AudioPipe::addPendingConnect(AudioPipe* ap) {
  /* a service thread whose lws_create_context failed leaves its slot NULL;
     round-robin over the live ones instead of dereferencing a dead slot */
  struct lws_context* ctx = nullptr;
  for (unsigned int i = 0; i < numContexts && !ctx; i++) {
    ctx = contexts[nchild++ % numContexts];
  }
  if (!ctx) {
    lwsl_err("%s AudioPipe::addPendingConnect no live lws context, failing connect\n", ap->m_uuid.c_str());
    ap->m_state = LWS_CLIENT_FAILED;
    ap->m_callback(ap->m_uuid.c_str(), AudioPipe::CONNECT_FAIL, "no lws context available", ap->isFinished());
    ap->setClosed();  // keep the reaper's waitForClose() from blocking forever
    return;
  }
  {
    std::lock_guard<std::mutex> guard(mutex_connects);
    pendingConnects.push_back(ap);
    lwsl_debug("%s after adding connect there are %lu pending connects\n",
      ap->m_uuid.c_str(), pendingConnects.size());
  }
  lws_cancel_service(ctx);
}
void AudioPipe::addPendingDisconnect(AudioPipe* ap) {
  /* Only a CONNECTED pipe may enter DISCONNECTING; see the audio_fork copy
     for the full rationale (close() racing a far-end drop previously
     overwrote DISCONNECTED and lws_callback_on_writable'd a freed wsi).
     Nothing calls close() in this module today, but the copies stay
     aligned. */
  LwsState_t expected = LWS_CLIENT_CONNECTED;
  if (!ap->m_state.compare_exchange_strong(expected, LWS_CLIENT_DISCONNECTING)) {
    return;
  }
  {
    std::lock_guard<std::mutex> guard(mutex_disconnects);
    pendingDisconnects.push_back(ap);
    lwsl_debug("%s after adding disconnect there are %lu pending disconnects\n", 
      ap->m_uuid.c_str(), pendingDisconnects.size());
  }
  lws_cancel_service(ap->m_vhd->context);
}
void AudioPipe::addPendingWrite(AudioPipe* ap) {
  {
    std::lock_guard<std::mutex> guard(mutex_writes);
    pendingWrites.push_back(ap);
  }
  lws_cancel_service(ap->m_vhd->context);
}

void AudioPipe::removeFromPending(AudioPipe* ap) {
  // Each list is processed by the lws service thread under its own mutex
  // (processPendingConnects/Disconnects/Writes read (*it)->m_state there), so
  // taking the same mutex here serializes removal with those reads: the pipe is
  // either still present and read while alive, or already gone — never read after
  // free. Locks are taken one at a time (never nested), so no lock-order deadlock.
  { std::lock_guard<std::mutex> guard(mutex_connects);    pendingConnects.remove(ap); }
  { std::lock_guard<std::mutex> guard(mutex_disconnects); pendingDisconnects.remove(ap); }
  { std::lock_guard<std::mutex> guard(mutex_writes);      pendingWrites.remove(ap); }
}

bool AudioPipe::lws_service_thread(unsigned int nServiceThread) {
  struct lws_context_creation_info info;

  const struct lws_protocols protocols[] = {
    {
      "",
      AudioPipe::lws_callback,
      sizeof(void *),
      1024,
    },
    { NULL, NULL, 0, 0 }
  };

  memset(&info, 0, sizeof info); 
  info.port = CONTEXT_PORT_NO_LISTEN; 
  info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
  info.protocols = protocols;
  info.ka_time = nTcpKeepaliveSecs;                    // tcp keep-alive timer
  info.ka_probes = 4;                   // number of times to try ka before closing connection
  info.ka_interval = 5;                 // time between ka's
  info.timeout_secs = 10;                // doc says timeout for "various processes involving network roundtrips"
  info.keepalive_timeout = 5;           // seconds to allow remote client to hold on to an idle HTTP/1.1 connection 
  info.timeout_secs_ah_idle = 10;       // secs to allow a client to hold an ah without using it
  info.retry_and_idle_policy = &retry;

  lwsl_notice("AudioPipe::lws_service_thread creating context in service thread %d.\n", nServiceThread);

  struct lws_context* myContext = lws_create_context(&info);
  contexts[nServiceThread].store(myContext);
  if (!myContext) {
    lwsl_err("AudioPipe::lws_service_thread failed creating context in service thread %d..\n", nServiceThread);
    return false;
  }

  int n;
  do {
    n = lws_service(myContext, 0);
  } while (n >= 0 && !stopRequested.load());

  lwsl_notice("AudioPipe::lws_service_thread ending in service thread %d\n", nServiceThread); 
  return true;
}

void AudioPipe::initialize(unsigned int nThreads, int loglevel, log_emit_function logger) {
  assert(nThreads > 0 && nThreads <= 10);
  lws_set_log_level(loglevel, logger);

  if (nThreads > 1) {
    /* Multi-context mode is capped to one service thread: the pending-CONNECT
       list is shared across contexts, and the adopting service thread writes
       ap->m_wsi / ap->m_vhd in connect_client() while another context's
       ESTABLISHED/ERROR callback scans exactly those fields under
       mutex_connects -- a ThreadSanitizer-verified data race (and
       libwebsockets' own logging path also races across service threads).
       Re-enable only after connect adoption is made per-context. */
    lwsl_err("AudioPipe::initialize %d service threads requested; capped to 1 (multi-context connect adoption is not thread-safe)\n", nThreads);
    nThreads = 1;
  }

  numContexts = nThreads;

  lwsl_notice("AudioPipe::initialize starting %d threads\n", nThreads);
  stopRequested.store(false);
  for (unsigned int i = 0; i < numContexts; i++) {
    serviceThreads.emplace_back(&AudioPipe::lws_service_thread, i);
  }
}

bool AudioPipe::deinitialize() {
  lwsl_notice("AudioPipe::deinitialize\n");
  // Signal every service thread to stop, wake each lws context, and JOIN them
  // before destroying contexts (no detached threads racing teardown).
  stopRequested.store(true);
  for (unsigned int i = 0; i < numContexts; i++) {
    if (contexts[i]) lws_cancel_service(contexts[i]);
  }
  for (auto& t : serviceThreads) {
    if (t.joinable()) t.join();
  }
  serviceThreads.clear();

  for (unsigned int i = 0; i < numContexts; i++)
  {
    lwsl_notice("AudioPipe::deinitialize destroying context %d of %d\n", i + 1, numContexts);
    if (contexts[i]) { lws_context_destroy(contexts[i]); contexts[i] = nullptr; }
  }
  return true;
}

// instance members
AudioPipe::AudioPipe(const char* uuid, const char* host, unsigned int port, const char* path,
  size_t bufLen, size_t minFreespace, const char* apiKey, notifyHandler_t callback, size_t minSendBytes) :
  m_state(LWS_CLIENT_IDLE), m_uuid(uuid), m_host(host), m_port(port), m_path(path),
  m_wsi(nullptr),
  m_audio_buffer_max_len(bufLen), m_audio_buffer_write_offset(LWS_PRE),
  m_audio_buffer_min_freespace(minFreespace), m_minSendBytes(minSendBytes),
  m_recv_buf(nullptr), m_recv_buf_ptr(nullptr), m_recv_buf_discarding(false),
  m_vhd(nullptr), m_callback(callback), m_apiKey(apiKey),
  m_gracefulShutdown(false), m_finished(false), m_closeSignaled(false) {

  m_audio_buffer = new uint8_t[m_audio_buffer_max_len];
}
AudioPipe::~AudioPipe() {
  // Drop any lingering references before freeing so the lws service thread cannot
  // dereference this pipe after it is gone (see removeFromPending).
  removeFromPending(this);
  if (m_audio_buffer) delete [] m_audio_buffer;
  /* m_recv_buf is malloc/realloc'd by the receive path -- it must be free()d,
     not delete[]d (mismatched allocator is UB and ASan-fatal). Non-null here
     whenever the pipe dies with a fragmented message still in flight. */
  if (m_recv_buf) free(m_recv_buf);
}

void AudioPipe::connect(void) {
  addPendingConnect(this);
}

bool AudioPipe::connect_client(struct lws_per_vhost_data *vhd) {
  assert(m_audio_buffer != nullptr);
  assert(m_vhd == nullptr);
  struct lws_client_connect_info i;

  memset(&i, 0, sizeof(i));
  i.context = vhd->context;
  i.port = m_port;
  i.address = m_host.c_str();
  i.path = m_path.c_str();
  i.host = i.address;
  i.origin = i.address;
  i.ssl_connection = LCCSCF_USE_SSL;
  //i.protocol = protocolName.c_str();
  i.pwsi = &(m_wsi);

  m_state = LWS_CLIENT_CONNECTING;
  m_vhd = vhd;

  m_wsi = lws_client_connect_via_info(&i);
  lwsl_debug("%s attempting connection, wsi is %p\n", m_uuid.c_str(), m_wsi);

  return nullptr != m_wsi;
}

void AudioPipe::bufferForSending(const char* text) {
  if (m_state != LWS_CLIENT_CONNECTED) return;
  {
    std::lock_guard<std::mutex> lk(m_text_mutex);
    m_metadata.append(text);
  }
  addPendingWrite(this);
}

// Send everything buffered as one binary message, if there is at least minBytes
// of it. Service thread only; returns whether a write was made.
bool AudioPipe::sendBufferedAudio(struct lws *wsi, size_t minBytes) {
  std::lock_guard<std::mutex> lk(m_audio_mutex);
  if (m_audio_buffer_write_offset <= LWS_PRE) return false;
  size_t datalen = m_audio_buffer_write_offset - LWS_PRE;
  if (datalen < minBytes) return false;
  int sent = lws_write(wsi, (unsigned char *) m_audio_buffer + LWS_PRE, datalen, LWS_WRITE_BINARY);
  /* lws_write returns int (-1 on fatal error); comparing it against
     the size_t datalen promoted -1 to SIZE_MAX and skipped the error
     branch entirely, so write failures were silently discarded */
  if (sent < (int) datalen) {
    lwsl_err("AudioPipe::lws_service_thread LWS_CALLBACK_CLIENT_WRITEABLE %s attemped to send %lu only sent %d wsi %p..\n", 
      m_uuid.c_str(), datalen, sent, wsi); 
  }
  m_audio_buffer_write_offset = LWS_PRE;
  return true;
}

void AudioPipe::unlockAudioBuffer() {
  if (m_audio_buffer_write_offset > LWS_PRE &&
      m_audio_buffer_write_offset - LWS_PRE >= m_minSendBytes) addPendingWrite(this);
  m_audio_mutex.unlock();
}

void AudioPipe::close() {
  if (m_state != LWS_CLIENT_CONNECTED) return;
  addPendingDisconnect(this);
}

void AudioPipe::finish() {
  if (m_state != LWS_CLIENT_CONNECTED) {
    // Not connected yet (still IDLE/CONNECTING): CloseStream can't be buffered
    // for sending until the handshake completes. Remember the request so
    // LWS_CALLBACK_CLIENT_ESTABLISHED can complete it once connected --
    // previously this was silently dropped, and if the connect subsequently
    // succeeded, nothing else in the codebase ever called finish()/close()
    // again for this pipe: the reaper's detached thread blocked forever in
    // waitForClose() and the socket to deepgram stayed open indefinitely.
    m_gracefulShutdown = true;
    // The connect may have completed concurrently between the state check
    // above and setting the flag; re-check rather than depending solely on
    // ESTABLISHED's own read of m_gracefulShutdown, which could already have
    // run (and seen it as still false) in that window. cppcheck's sequential
    // data-flow analysis can't see that m_state is a cross-thread atomic
    // another thread may mutate between the two reads -- this recheck is the
    // point, not redundant.
    // cppcheck-suppress identicalInnerCondition
    if (m_state != LWS_CLIENT_CONNECTED) return;
  }
  if (m_finished.exchange(true)) return; // already finished by a concurrent caller
  bufferForSending("{\"type\": \"CloseStream\"}");
}

void AudioPipe::setClosed() {
  // set-once: fulfill the promise exactly once no matter which terminal path runs
  bool expected = false;
  if (m_closeSignaled.compare_exchange_strong(expected, true)) {
    m_promise.set_value();
  }
}

void AudioPipe::waitForClose() {
  std::shared_future<void> sf(m_promise.get_future());
  sf.wait();
  return;
}
