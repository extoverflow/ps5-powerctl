/* SPDX-License-Identifier: GPL-3.0-or-later */
/* powerctl: a small web page and HTTP API to restart the PS5 or put it into
 * rest mode. Runs in the background after launch.
 *
 *   GET  /              web page with Restart and Rest mode buttons
 *   GET  /api/status    {"ok":true,"actions":["reboot","rest"]}
 *   POST /api/reboot    restart the console
 *   POST /api/rest      enter rest mode
 *   POST /api/stop      stop powerctl
 *
 * Actions reply first, then run after a short delay so the caller gets its
 * answer. They use libSceSystemService's state-manager calls, the same orderly
 * paths the console's own power menu uses. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DIR     "/data/powerctl"
#define LOCK    DIR "/powerctl.lock"
#define PORT    18990
#define REQ_MAX 2048

typedef struct notify_request {
  char useless1[45];
  char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t*, size_t, int);
int sceNetInit(void);
int sceSystemStateMgrReboot(void);
int sceSystemStateMgrEnterStandby(void);

enum action { NONE, REBOOT, REST, STOP };

static const char PAGE[] =
"<!DOCTYPE html><html lang=en><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>PS5 power</title><style>"
"body{font:16px system-ui,sans-serif;background:#111;color:#eee;margin:0;"
"display:flex;min-height:100vh;align-items:center;justify-content:center}"
"main{width:min(22rem,90vw);text-align:center}"
"h1{font-size:1.3rem;font-weight:600;margin:0 0 1.5rem}"
"button{display:block;width:100%;padding:1rem;margin:.75rem 0;border:0;"
"border-radius:.6rem;font:inherit;font-weight:600;cursor:pointer;color:#fff}"
"#reboot{background:#2563eb}#rest{background:#d97706}"
"button:disabled{opacity:.5;cursor:default}"
"#msg{min-height:1.5rem;margin-top:1rem;color:#aaa}"
"code{font-size:.8rem;color:#888}</style></head><body><main>"
"<h1>PS5 power</h1>"
"<button id=reboot>Restart</button>"
"<button id=rest>Rest mode</button>"
"<div id=msg></div>"
"<p><code>POST /api/reboot &middot; POST /api/rest</code></p>"
"<script>"
"const L={reboot:'Restart the PS5',rest:'Put the PS5 into rest mode'};"
"for(const a in L)document.getElementById(a).onclick=async()=>{"
"if(!confirm(L[a]+'?'))return;"
"const m=document.getElementById('msg');"
"document.querySelectorAll('button').forEach(b=>b.disabled=true);"
"try{const r=await fetch('/api/'+a,{method:'POST'});const j=await r.json();"
"m.textContent=j.ok?L[a].replace('Put','Putting').replace('Restart','Restarting')+'...':'Failed: '+(j.error||r.status);}"
"catch(e){m.textContent='No answer: '+e;}};"
"</script></main></body></html>";


static void
notify(const char *msg) {
  notify_request_t req;

  memset(&req, 0, sizeof req);
  strncpy(req.message, msg, sizeof req.message - 1);
  sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}


static int
send_all(int fd, const char *buf, size_t len) {
  while(len > 0) {
    ssize_t n = send(fd, buf, len, 0);

    if(n <= 0) {
      return -1;
    }
    buf += n;
    len -= (size_t)n;
  }
  return 0;
}


static void
reply(int fd, const char *status, const char *type, const char *body) {
  char hdr[320];
  int len = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %s\r\n"
                     "Content-Type: %s\r\n"
                     "Cache-Control: no-store\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Connection: close\r\n"
                     "Content-Length: %zu\r\n\r\n",
                     status, type, strlen(body));

  if(len > 0) {
    send_all(fd, hdr, (size_t)len);
  }
  send_all(fd, body, strlen(body));
}


static void
reply_json(int fd, const char *status, const char *body) {
  reply(fd, status, "application/json", body);
}


/* Answer one request and return the action it asks for. */
static enum action
serve_conn(int fd) {
  char req[REQ_MAX];
  char *path, *end, *query;
  struct pollfd p = { .fd = fd, .events = POLLIN, .revents = 0 };
  ssize_t n;
  int post;

  if(poll(&p, 1, 2000) <= 0) {
    return NONE;
  }
  n = recv(fd, req, sizeof req - 1, 0);
  if(n <= 0) {
    return NONE;
  }
  req[n] = '\0';

  if(strncmp(req, "GET ", 4) == 0) {
    post = 0;
    path = req + 4;
  } else if(strncmp(req, "POST ", 5) == 0) {
    post = 1;
    path = req + 5;
  } else if(strncmp(req, "OPTIONS ", 8) == 0) {
    reply(fd, "204 No Content", "text/plain",  "");
    return NONE;
  } else {
    reply_json(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"bad request\"}\n");
    return NONE;
  }
  end = strchr(path, ' ');
  if(end) {
    *end = '\0';
  }
  query = strchr(path, '?');
  if(query) {
    *query = '\0';
  }

  if(!strcmp(path, "/") || !strcmp(path, "/index.html")) {
    reply(fd, "200 OK", "text/html; charset=utf-8", PAGE);
  } else if(!strcmp(path, "/api/status")) {
    reply_json(fd, "200 OK", "{\"ok\":true,\"actions\":[\"reboot\",\"rest\"]}\n");
  } else if(!strcmp(path, "/api/reboot") || !strcmp(path, "/api/rest")
            || !strcmp(path, "/api/stop")) {
    if(!post) {
      reply_json(fd, "405 Method Not Allowed",
                 "{\"ok\":false,\"error\":\"use POST\"}\n");
      return NONE;
    }
    if(!strcmp(path, "/api/reboot")) {
      reply_json(fd, "200 OK", "{\"ok\":true,\"action\":\"reboot\"}\n");
      return REBOOT;
    }
    if(!strcmp(path, "/api/rest")) {
      reply_json(fd, "200 OK", "{\"ok\":true,\"action\":\"rest\"}\n");
      return REST;
    }
    reply_json(fd, "200 OK", "{\"ok\":true,\"action\":\"stop\"}\n");
    return STOP;
  } else {
    reply_json(fd, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}\n");
  }
  return NONE;
}


static void
run_action(enum action a) {
  char msg[96];
  int rc;

  if(a == REBOOT) {
    notify("Restarting PS5...");
    usleep(500 * 1000);
    rc = sceSystemStateMgrReboot();
  } else {
    notify("Entering rest mode...");
    usleep(500 * 1000);
    rc = sceSystemStateMgrEnterStandby();
  }
  if(rc != 0) {
    snprintf(msg, sizeof msg, "powerctl: %s failed: 0x%08x",
             a == REBOOT ? "restart" : "rest mode", rc);
    notify(msg);
  }
}


/* The listening socket on PORT, or -1. Bind can fail for a while after the
 * console wakes from rest mode, until its network is up again. */
static int
open_listener(void) {
  struct sockaddr_in addr;
  int one = 1;
  int srv = socket(AF_INET, SOCK_STREAM, 0);

  if(srv < 0) {
    return -1;
  }
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(PORT);
  if(bind(srv, (struct sockaddr *)&addr, sizeof addr) || listen(srv, 8)) {
    close(srv);
    return -1;
  }
  return srv;
}


/* Wall-clock seconds; a jump between two polls means the process was frozen
 * (rest mode and back), after which the old socket no longer works. */
static time_t
now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return ts.tv_sec;
}


int
main() {
  char msg[128];
  int srv, lock, fails = 0, tries = 0;
  time_t last;

  mkdir(DIR, 0777);
  lock = open(LOCK, O_CREAT | O_RDWR, 0666);
  if(lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
    notify("powerctl: already running");
    return 0;
  }
  signal(SIGPIPE, SIG_IGN);
  sceNetInit();

  srv = open_listener();
  if(srv < 0) {
    snprintf(msg, sizeof msg, "powerctl: bind :%d failed: %s", PORT, strerror(errno));
    notify(msg);
    close(lock);
    return 1;
  }
  snprintf(msg, sizeof msg, "powerctl running on port %d", PORT);
  notify(msg);
  last = now_s();

  for(;;) {
    struct pollfd pfd = { .fd = srv, .events = POLLIN };
    int r, c;
    enum action a;
    time_t t;

    r = srv >= 0 ? poll(&pfd, 1, 1000) : (usleep(1000 * 1000), 0);
    t = now_s();

    /* Rebuild the socket after a freeze (rest mode), an error on it, or
     * repeated accept failures; retry each second until bind works. */
    if(srv >= 0 && (t - last > 5 || (r > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))
                    || fails >= 5)) {
      close(srv);
      srv = -1;
      fails = 0;
      tries = 0;
    }
    last = t;
    if(srv < 0) {
      srv = open_listener();
      if(srv >= 0) {
        snprintf(msg, sizeof msg, "powerctl back on port %d", PORT);
        notify(msg);
      } else if(++tries == 30) {
        snprintf(msg, sizeof msg, "powerctl: cannot bind :%d yet: %s", PORT, strerror(errno));
        notify(msg);
      }
      continue;
    }
    if(r <= 0 || !(pfd.revents & POLLIN)) {
      continue;
    }

    c = accept(srv, NULL, NULL);
    if(c < 0) {
      if(errno != EINTR && errno != ECONNABORTED) {
        fails++;
      }
      continue;
    }
    fails = 0;
    a = serve_conn(c);
    close(c);

    if(a == STOP) {
      notify("powerctl stopped");
      close(srv);
      close(lock);
      return 0;
    }
    if(a != NONE) {
      run_action(a);
      last = now_s();
    }
  }
}
