/*
 * viewd - the bay's single-line view, served from QNX over HTTP.
 *
 *   GET /       the page: the single-line diagram and the latest commands
 *   GET /state  JSON: each breaker's state, read from /dev/breaker/<name>,
 *               and the latest "accepted:" and "refused:" lines of the
 *               outstation and breakerd logs, with counts
 *
 * viewd only reads. It opens the breakers read-only, as any process may, and
 * runs under its own uid.
 *
 * Copyright (c) 2026 the No Rogue Trip authors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_EVENTS 14
#define MAX_LOG (512 * 1024)

static const char *breakers[] = { "Q1", "Q2", "ES2" };
static const char *log_paths[2] = { "outstation.log", "breakerd.log" };

static const char page[] =
    "<!doctype html><html><head><meta charset='utf-8'><title>Bay 1 - single-line view</title>\n"
    "<style>\n"
    "body{margin:0;font-family:'Segoe UI',Helvetica,Arial,sans-serif;background:#f3f4f6;color:#1d2530}\n"
    "header{background:#1d2530;color:#fff;padding:14px 24px;font-size:24px;display:flex;justify-content:space-between;align-items:baseline}\n"
    "header small{color:#a9b8c8;font-size:15px}\n"
    "main{display:flex;gap:18px;padding:18px}\n"
    ".card{background:#fff;border-radius:10px;box-shadow:0 1px 4px rgba(0,0,0,.14);padding:14px 18px}\n"
    "#sld{flex:0 0 520px}#ev{flex:1;min-width:0}\n"
    "h2{margin:0 0 8px;font-size:19px}\n"
    "table{width:100%;border-collapse:collapse;font-size:15px}\n"
    "td{padding:6px 6px;border-bottom:1px solid #e5e8ec;vertical-align:top}\n"
    "td.t{color:#5b6b7d;white-space:nowrap}\n"
    ".k{font-weight:700;border-radius:4px;padding:2px 8px;color:#fff;font-size:13px}\n"
    ".refused{background:#c62828}.accepted{background:#2e7d32}\n"
    ".src{color:#5b6b7d;font-size:13px}\n"
    ".counts{font-size:16px;margin-top:6px;line-height:1.6}\n"
    "</style></head><body>\n"
    "<header><span>Substation bay 1 &middot; single-line view</span><small>served by viewd on QNX 8.0 &middot; read-only</small></header>\n"
    "<main><div class='card' id='sld'><h2>Breakers</h2><svg id='d' viewBox='0 0 500 370' width='500' height='370'></svg>\n"
    "<div class='counts' id='c'></div></div>\n"
    "<div class='card' id='ev'><h2>Commands, accepted and refused <small style='font-weight:400;color:#5b6b7d'>(times in UTC)</small></h2><table id='t'></table></div></main>\n"
    "<script>\n"
    "var RED='#c62828',GREEN='#2e7d32',GREY='#9aa5b1';\n"
    "function esc(s){return s.split('&').join('&amp;').split('<').join('&lt;').split('>').join('&gt;');}\n"
    "function line(x1,y1,x2,y2,c,w){return `<line x1='${x1}' y1='${y1}' x2='${x2}' y2='${y2}' stroke='${c}' stroke-width='${w||5}'/>`;}\n"
    "function text(x,y,s,c,sz,b){return `<text x='${x}' y='${y}' fill='${c||'#1d2530'}' font-size='${sz||17}' font-weight='${b?700:400}'>${s}</text>`;}\n"
    "function breaker(x,y,n,st){var cl=st==='CLOSED';\n"
    " return `<rect x='${x-22}' y='${y-22}' width='44' height='44' rx='5' fill='${cl?RED:'#fff'}' stroke='${cl?RED:GREEN}' stroke-width='4'/>`\n"
    "  +text(x+34,y-3,n,0,19,1)+text(x+34,y+19,st,cl?RED:GREEN,16,1);}\n"
    "function draw(b){var q1=b.Q1==='CLOSED',q2=b.Q2==='CLOSED',es=b.ES2==='CLOSED';\n"
    " var f2=q2?RED:(es?GREEN:GREY),s='';\n"
    " s+=line(30,50,470,50,RED,9)+text(30,34,'11 kV busbar (energised)',RED,15,1);\n"
    " s+=line(130,50,130,128,RED)+breaker(130,150,'Q1',b.Q1)+line(130,172,130,300,q1?RED:GREY);\n"
    " s+=text(92,330,'Feeder 1',0,17,1)+text(92,352,q1?'energised':'de-energised',q1?RED:GREY,15);\n"
    " s+=line(330,50,330,128,RED)+breaker(330,150,'Q2',b.Q2)+line(330,172,330,300,f2);\n"
    " s+=line(330,250,372,250,f2)+line(372,250,es?420:414,es?250:224,es?GREEN:GREY,5)+line(420,250,446,250,es?GREEN:GREY);\n"
    " s+=line(446,236,446,264,GREEN,4)+line(453,242,453,258,GREEN,4)+line(460,247,460,253,GREEN,4);\n"
    " s+=text(372,286,'ES2',0,19,1)+text(372,306,b.ES2,es?GREEN:GREY,16,1);\n"
    " s+=text(292,330,'Feeder 2',0,17,1)+text(292,352,q2?'energised':(es?'earthed for work':'de-energised'),f2,15);\n"
    " document.getElementById('d').innerHTML=s;}\n"
    "function load(){fetch('/state').then(function(r){return r.json();}).then(function(j){\n"
    " draw(j.breakers);\n"
    " var c=j.counts;document.getElementById('c').innerHTML=\n"
    "  `<span style='color:${RED}'>&#9632;</span> closed, energised &nbsp; <span style='color:${GREEN}'>&#9633;</span> open &nbsp; <span style='color:${GREEN}'>&#9644;</span> earthed<br>`+\n"
    "  `outstation: <b>${c.outstation.accepted}</b> accepted, <b style='color:${RED}'>${c.outstation.refused}</b> refused<br>`+\n"
    "  `breaker devices: <b>${c.breakerd.accepted}</b> accepted, <b style='color:${RED}'>${c.breakerd.refused}</b> refused`;\n"
    " var h='';j.events.slice().reverse().forEach(function(e){\n"
    "  h+=`<tr><td class='t'>${e.t.slice(0,8)}</td><td><span class='k ${e.kind}'>${e.kind}</span></td>`+\n"
    "     `<td><span class='src'>${e.src==='breakerd'?'breaker device':'outstation'}</span><br>${esc(e.text)}</td></tr>`;});\n"
    " document.getElementById('t').innerHTML=h;}).catch(function(){});}\n"
    "load();setInterval(load,500);\n"
    "</script></body></html>\n";

struct buf {
    char *p;
    size_t len, cap;
};

static void put(struct buf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        char *p;
        while (c < b->len + n + 1)
            c *= 2;
        if ((p = realloc(b->p, c)) == NULL)
            return;
        b->p = p;
        b->cap = c;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void puts_b(struct buf *b, const char *s)
{
    put(b, s, strlen(s));
}

static void put_str(struct buf *b, const char *s, size_t n)
{
    put(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '"' || c == '\\') {
            put(b, "\\", 1);
            put(b, &c, 1);
        } else if ((unsigned char)c >= 0x20)
            put(b, &c, 1);
    }
    put(b, "\"", 1);
}

static const char *breaker_state(const char *name)
{
    char path[64], text[32];
    ssize_t n;
    int fd;

    snprintf(path, sizeof path, "/dev/breaker/%s", name);
    if ((fd = open(path, O_RDONLY)) < 0)
        return "UNKNOWN";
    n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0)
        return "UNKNOWN";
    text[n] = '\0';
    return strstr(text, " CLOSED") ? "CLOSED" : strstr(text, " OPEN") ? "OPEN" : "UNKNOWN";
}

/* the last MAX_LOG bytes of a log, NUL-terminated; free() it */
static char *read_log(const char *path)
{
    struct stat st;
    char *p;
    ssize_t n;
    off_t off = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0)
        return NULL;
    if (fstat(fd, &st) == 0 && st.st_size > MAX_LOG)
        off = st.st_size - MAX_LOG;
    if ((p = malloc(MAX_LOG + 1)) == NULL || lseek(fd, off, SEEK_SET) < 0 || (n = read(fd, p, MAX_LOG)) < 0) {
        free(p);
        close(fd);
        return NULL;
    }
    p[n] = '\0';
    close(fd);
    return p;
}

struct event {
    const char *t, *src, *text;
    size_t tl, sl, xl;
    int refused;
};

/* lines look like "19:14:22.747Z outstation: refused: <text>" */
static int parse_log(char *log, struct event *ev, int max, unsigned long *acc, unsigned long *ref)
{
    int n = 0;
    for (char *line = log; line && *line;) {
        char *end = strchr(line, '\n'), *sp, *colon;
        if (end)
            *end = '\0';
        if ((sp = strchr(line, ' ')) != NULL && (colon = strstr(sp + 1, ": ")) != NULL) {
            const char *rest = colon + 2;
            int refused = strncmp(rest, "refused: ", 9) == 0;
            if (refused || strncmp(rest, "accepted: ", 10) == 0) {
                struct event e = { line, sp + 1, rest + (refused ? 9 : 10), (size_t)(sp - line), (size_t)(colon - sp - 1),
                                   0, refused };
                e.xl = strlen(e.text);
                if ((colon = strstr(e.text, " [accepted ")) != NULL) /* breakerd's running totals */
                    e.xl = (size_t)(colon - e.text);
                if (refused)
                    (*ref)++;
                else
                    (*acc)++;
                if (n == max) {
                    memmove(ev, ev + 1, sizeof *ev * (size_t)(max - 1));
                    n--;
                }
                ev[n++] = e;
            }
        }
        line = end ? end + 1 : NULL;
    }
    return n;
}

static void state_json(struct buf *b)
{
    struct event ev[2][MAX_EVENTS], *out[2 * MAX_EVENTS];
    unsigned long acc[2] = { 0, 0 }, ref[2] = { 0, 0 };
    char *logs[2], num[64];
    int n[2], i[2] = { 0, 0 }, m = 0, first;

    puts_b(b, "{\"breakers\":{");
    for (size_t k = 0; k < sizeof breakers / sizeof breakers[0]; k++) {
        if (k)
            put(b, ",", 1);
        put_str(b, breakers[k], strlen(breakers[k]));
        put(b, ":", 1);
        puts_b(b, "\"");
        puts_b(b, breaker_state(breakers[k]));
        puts_b(b, "\"");
    }
    for (int k = 0; k < 2; k++) {
        logs[k] = read_log(log_paths[k]);
        n[k] = logs[k] ? parse_log(logs[k], ev[k], MAX_EVENTS, &acc[k], &ref[k]) : 0;
    }
    /* merge the two logs by time stamp; each is already in order */
    while (i[0] < n[0] || i[1] < n[1]) {
        int k = i[1] >= n[1] ? 0
              : i[0] >= n[0] ? 1
              : strncmp(ev[0][i[0]].t, ev[1][i[1]].t, ev[0][i[0]].tl) <= 0 ? 0 : 1;
        out[m++] = &ev[k][i[k]++];
    }
    snprintf(num, sizeof num, "},\"counts\":{\"outstation\":{\"accepted\":%lu,\"refused\":%lu},", acc[0], ref[0]);
    puts_b(b, num);
    snprintf(num, sizeof num, "\"breakerd\":{\"accepted\":%lu,\"refused\":%lu}},\"events\":[", acc[1], ref[1]);
    puts_b(b, num);
    first = 1;
    for (int k = m > MAX_EVENTS ? m - MAX_EVENTS : 0; k < m; k++) {
        const struct event *e = out[k];
        puts_b(b, first ? "{\"t\":" : ",{\"t\":");
        first = 0;
        put_str(b, e->t, e->tl);
        puts_b(b, ",\"src\":");
        put_str(b, e->src, e->sl);
        puts_b(b, e->refused ? ",\"kind\":\"refused\",\"text\":" : ",\"kind\":\"accepted\",\"text\":");
        put_str(b, e->text, e->xl);
        put(b, "}", 1);
    }
    puts_b(b, "]}");
    free(logs[0]);
    free(logs[1]);
}

static void send_all(int c, const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = send(c, p, n, 0);
        if (w <= 0)
            return;
        p += w;
        n -= (size_t)w;
    }
}

static void reply(int c, const char *status, const char *type, const char *body, size_t len)
{
    char h[256];
    int hl = snprintf(h, sizeof h,
                      "HTTP/1.0 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                      "Connection: close\r\n\r\n",
                      status, type, len);
    send_all(c, h, (size_t)hl);
    send_all(c, body, len);
}

static void serve(int c)
{
    char req[2048], path[256] = "";
    ssize_t n = recv(c, req, sizeof req - 1, 0);

    if (n <= 0)
        return;
    req[n] = '\0';
    if (sscanf(req, "GET %255s", path) != 1)
        reply(c, "405 Method Not Allowed", "text/plain", "GET only\n", 9);
    else if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)
        reply(c, "200 OK", "text/html; charset=utf-8", page, sizeof page - 1);
    else if (strcmp(path, "/state") == 0) {
        struct buf b = { 0 };
        state_json(&b);
        reply(c, "200 OK", "application/json", b.p ? b.p : "{}", b.p ? b.len : 2);
        free(b.p);
    } else
        reply(c, "404 Not Found", "text/plain", "not found\n", 10);
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    int port = 4270, run_uid = -1, s, one = 1, opt;

    while ((opt = getopt(argc, argv, "p:u:o:b:")) != -1) {
        if (opt == 'p')
            port = atoi(optarg);
        else if (opt == 'u')
            run_uid = atoi(optarg);
        else if (opt == 'o')
            log_paths[0] = optarg;
        else if (opt == 'b')
            log_paths[1] = optarg;
        else {
            fprintf(stderr, "usage: viewd [-p port] [-u run_uid] [-o outstation.log] [-b breakerd.log]\n");
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 8) < 0) {
        perror("bind");
        return 1;
    }
    if (run_uid >= 0 && getuid() == 0 && (setgroups(0, NULL) == -1 || setgid(run_uid) == -1 || setuid(run_uid) == -1)) {
        perror("dropping root");
        return 1;
    }
    printf("viewd: serving the single-line view on port %d as uid %d\n", port, (int)getuid());
    fflush(stdout);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            return 1;
        }
        serve(c);
        close(c);
    }
}
