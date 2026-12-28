#include "https.h"

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include "common.h"
#include "roots.h"

#define SOC_BUFFER_SIZE     0x20000     // sockets' shared memory, only while checking
#define READ_TIMEOUT_MS     15000
#define RECV_BUFFER_SIZE    4096

static u32 *s_socBuffer;
static bool s_socOk;

bool Net_Online(void)
{
    u32 status = 0;
    if (R_FAILED(acInit()))
        return true;    // can't tell: try anyway
    Result res = ACU_GetWifiStatus(&status);
    acExit();
    return R_FAILED(res) || status != 0;
}

bool Net_Begin(void)
{
    if (s_socOk)
        return true;
    s_socBuffer = memalign(0x1000, SOC_BUFFER_SIZE);
    if (s_socBuffer == NULL)
        return false;
    Result res = socInit(s_socBuffer, SOC_BUFFER_SIZE);
    if (R_FAILED(res))
    {
        Log("socInit: %08lX", res);
        free(s_socBuffer);
        s_socBuffer = NULL;
        return false;
    }
    s_socOk = true;
    return true;
}

void Net_End(void)
{
    Https_Close();      // before the sockets go
    if (!s_socOk)
        return;
    socExit();
    free(s_socBuffer);
    s_socBuffer = NULL;
    s_socOk = false;
}

// ---- sockets (libctru) as mbedTLS's I/O: only what TLS needs -----------------------------------------

static int TcpConnect(const char *host, int port)
{
    struct addrinfo hints, *res = NULL;
    char portText[8];
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portText, sizeof(portText), "%d", port);
    if (getaddrinfo(host, portText, &hints, &res) != 0 || res == NULL)
    {
        Log("dns %s failed", host);
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) != 0)
    {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0)
        Log("connect %s failed", host);
    return fd;
}

static int BioSend(void *ctx, const unsigned char *buf, size_t len)
{
    int ret = send(*(int *)ctx, buf, len, 0);
    return ret >= 0 ? ret : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int BioRecv(void *ctx, unsigned char *buf, size_t len, uint32_t timeout)
{
    struct pollfd p = { *(int *)ctx, POLLIN, 0 };
    int ready = poll(&p, 1, (int)timeout);
    if (ready == 0)
        return MBEDTLS_ERR_SSL_TIMEOUT;
    if (ready < 0)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int ret = recv(*(int *)ctx, buf, len, 0);
    if (ret == 0)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    return ret > 0 ? ret : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

// Entropy from the console's own generator (ps:ps), not from whatever sslc would give.
static int ConsoleEntropy(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    *olen = 0;
    if (R_FAILED(psInit()))
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    Result res = PS_GenerateRandomBytes(output, len);
    psExit();
    if (R_FAILED(res))
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = len;
    return 0;
}

// ---- the connection --------------------------------------------------------------------------------
//
// One connection serves all the requests of a check (HTTP keep-alive): a TLS handshake is by far the most
// expensive thing the notifier does (key exchange and certificate chain, in software, on the ARM11), and a
// check used to pay it 2 to 6 times. The TLS session is also kept between checks, so the next check's
// handshake is the short, symmetric-only resumption (no key exchange, no certificate chain to verify: only the
// needed). If the server doesn't resume, the full handshake is done as before.

static struct
{
    bool                     open;
    char                     host[64];
    int                      fd;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_x509_crt         roots;
    unsigned char           *buffer;
} g_conn = { .fd = -1 };

// The TLS session between two checks, serialized into this array (a ticket and the master secret, well under
// 2 KB): kept as heap blocks it would sit above the sockets' buffer and stop Heap_Trim giving that memory back.
#define SESSION_BYTES       2048
static unsigned char       g_sessionBytes[SESSION_BYTES];
static size_t              g_sessionLength;
static bool                g_haveSession;

// X25519 first (the cheapest here), then P-256. Not P-384: the default list would offer it first.
static const mbedtls_ecp_group_id g_curves[] = { MBEDTLS_ECP_DP_CURVE25519, MBEDTLS_ECP_DP_SECP256R1,
                                                 MBEDTLS_ECP_DP_NONE };

static void ConnFree(void)
{
    if (g_conn.fd >= 0)
    {
        if (g_conn.open)
            mbedtls_ssl_close_notify(&g_conn.ssl);
        close(g_conn.fd);
        g_conn.fd = -1;
    }
    mbedtls_ssl_free(&g_conn.ssl);
    mbedtls_ssl_config_free(&g_conn.conf);
    mbedtls_x509_crt_free(&g_conn.roots);
    mbedtls_ctr_drbg_free(&g_conn.drbg);
    mbedtls_entropy_free(&g_conn.entropy);
    free(g_conn.buffer);
    g_conn.buffer = NULL;
    g_conn.open = false;
}

void Https_Close(void)
{
    if (g_conn.fd >= 0 || g_conn.buffer != NULL)
        ConnFree();
}

enum { OPEN_OK = 0, OPEN_TLS_FAILED, OPEN_NO_NETWORK };

static int ConnOpen(const char *host, bool tryResume)
{
    int  ret;
    bool resume = tryResume && g_haveSession;

    mbedtls_entropy_init(&g_conn.entropy);
    mbedtls_ctr_drbg_init(&g_conn.drbg);
    mbedtls_ssl_init(&g_conn.ssl);
    mbedtls_ssl_config_init(&g_conn.conf);
    mbedtls_x509_crt_init(&g_conn.roots);
    g_conn.fd = -1;
    g_conn.open = false;
    snprintf(g_conn.host, sizeof(g_conn.host), "%s", host);

    mbedtls_entropy_add_source(&g_conn.entropy, ConsoleEntropy, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    ret = mbedtls_ctr_drbg_seed(&g_conn.drbg, mbedtls_entropy_func, &g_conn.entropy, (const unsigned char *)"tcnotify", 8);
    // The roots are parsed even for a resumption: if the server refuses it, the full handshake that follows
    // must be checked against them (skipping them would make that handshake fail and cost a second one).
    if (ret == 0)
        ret = mbedtls_x509_crt_parse(&g_conn.roots, (const unsigned char *)NOTIFIER_ROOTS, sizeof(NOTIFIER_ROOTS));
    if (ret < 0)
        goto tls_failed;

    g_conn.fd = TcpConnect(host, 443);
    if (g_conn.fd < 0)
    {
        ConnFree();
        return OPEN_NO_NETWORK;
    }
    ret = mbedtls_ssl_config_defaults(&g_conn.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0)
        goto tls_failed;
    mbedtls_ssl_conf_authmode(&g_conn.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&g_conn.conf, &g_conn.roots, NULL);
    mbedtls_ssl_conf_rng(&g_conn.conf, mbedtls_ctr_drbg_random, &g_conn.drbg);
    mbedtls_ssl_conf_read_timeout(&g_conn.conf, READ_TIMEOUT_MS);
    mbedtls_ssl_conf_curves(&g_conn.conf, g_curves);
    if ((ret = mbedtls_ssl_setup(&g_conn.ssl, &g_conn.conf)) != 0 ||
        (ret = mbedtls_ssl_set_hostname(&g_conn.ssl, host)) != 0)
        goto tls_failed;
    mbedtls_ssl_set_bio(&g_conn.ssl, &g_conn.fd, BioSend, NULL, BioRecv);
    if (resume)
    {
        mbedtls_ssl_session saved;
        mbedtls_ssl_session_init(&saved);
        // set_session copies it: the temporary goes right away
        if (mbedtls_ssl_session_load(&saved, g_sessionBytes, g_sessionLength) != 0 ||
            mbedtls_ssl_set_session(&g_conn.ssl, &saved) != 0)
            resume = false;
        mbedtls_ssl_session_free(&saved);
    }

    u64 started = osGetTime();
    while ((ret = mbedtls_ssl_handshake(&g_conn.ssl)) != 0)
    {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
            goto tls_failed;
    }
    // Saved for the next check (a new ticket may have come with this one).
    g_haveSession = false;
    {
        mbedtls_ssl_session fresh;
        mbedtls_ssl_session_init(&fresh);
        if (mbedtls_ssl_get_session(&g_conn.ssl, &fresh) == 0)
            g_haveSession = mbedtls_ssl_session_save(&fresh, g_sessionBytes, sizeof(g_sessionBytes), &g_sessionLength) == 0;
        mbedtls_ssl_session_free(&fresh);
    }
    g_conn.buffer = malloc(RECV_BUFFER_SIZE);
    if (g_conn.buffer == NULL)
    {
        g_conn.open = true;     // so that ConnFree closes the TLS session properly
        ConnFree();
        return OPEN_NO_NETWORK;
    }
    g_conn.open = true;
    Log("https %s: connected in %lu ms (%s)", host, (unsigned long)(osGetTime() - started),
        resume ? "resumption asked" : "full handshake");
    return OPEN_OK;

tls_failed:
    Log("https %s: tls -0x%04X%s", host, (unsigned)-ret, resume ? " (with the saved session)" : "");
    ConnFree();
    return OPEN_TLS_FAILED;
}

// ---- one request / response ---------------------------------------------------------------------------

typedef struct
{
    HttpBodyFn onBody;
    void      *user;
    int        status;
    bool       headersDone;
    bool       chunked;
    long       contentLength;   // -1 when the header is absent
    bool       closeAfter;      // "Connection: close": no next request on this connection
    bool       closeDelimited;  // neither chunked nor a length: the body ends when the server closes
    char       line[512];
    int        lineLen;
    long       remaining;       // in the current chunk (or left of the body); -1 while reading a chunk-size line
    bool       chunkTrailer;
    bool       lastChunk;       // the 0-size chunk was read: waiting for the empty line that ends the message
    bool       ended;
} Response;

// Whether a header value ("keep-alive, close") holds the word, whatever its case.
static bool HasToken(const char *value, const char *token)
{
    size_t length = strlen(token);
    for (; *value != '\0'; value++)
        if (strncasecmp(value, token, length) == 0)
            return true;
    return false;
}

static void HeaderLine(Response *r, const char *line)
{
    if (r->status == 0)
    {
        // "HTTP/1.1 200 OK"
        const char *space = strchr(line, ' ');
        r->status = space != NULL ? atoi(space + 1) : 0;
        return;
    }
    if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 && HasToken(line + 18, "chunked"))
        r->chunked = true;
    else if (strncasecmp(line, "Content-Length:", 15) == 0)
        r->contentLength = strtol(line + 15, NULL, 10);
    else if (strncasecmp(line, "Connection:", 11) == 0 && HasToken(line + 11, "close"))
        r->closeAfter = true;
}

// Raw bytes after the headers: decodes chunked transfer, hands the body over.
static void Body(Response *r, const char *data, size_t length)
{
    if (!r->chunked)
    {
        if (r->closeDelimited)
        {
            r->onBody(data, length, r->user);
            return;
        }
        size_t take = (size_t)r->remaining < length ? (size_t)r->remaining : length;
        if (take > 0)
            r->onBody(data, take, r->user);
        r->remaining -= (long)take;
        if (r->remaining <= 0)
            r->ended = true;
        return;
    }
    size_t i = 0;
    while (i < length && !r->ended)
    {
        if (r->remaining > 0)
        {
            size_t take = (size_t)r->remaining < length - i ? (size_t)r->remaining : length - i;
            r->onBody(data + i, take, r->user);
            r->remaining -= take;
            i += take;
            if (r->remaining == 0)
            {
                r->remaining = -1;
                r->chunkTrailer = true;     // the CRLF after the chunk
            }
            continue;
        }
        char c = data[i++];
        if (c == '\r')
            continue;
        if (c != '\n')
        {
            if (r->lineLen < (int)sizeof(r->line) - 1)
                r->line[r->lineLen++] = c;
            continue;
        }
        r->line[r->lineLen] = '\0';
        if (r->lastChunk)
        {
            // Trailer lines (none in practice) end at an empty line: only then is the whole message read,
            // and the connection clean for the next request.
            if (r->lineLen == 0)
                r->ended = true;
            r->lineLen = 0;
            continue;
        }
        if (r->chunkTrailer && r->lineLen == 0)
        {
            r->chunkTrailer = false;
            continue;
        }
        r->chunkTrailer = false;
        long size = strtol(r->line, NULL, 16);
        r->lineLen = 0;
        if (size <= 0)
            r->lastChunk = true;
        else
            r->remaining = size;
    }
}

static void Feed(Response *r, const char *data, size_t length)
{
    size_t i = 0;
    while (!r->headersDone && i < length)
    {
        char c = data[i++];
        if (c == '\r')
            continue;
        if (c != '\n')
        {
            if (r->lineLen < (int)sizeof(r->line) - 1)
                r->line[r->lineLen++] = c;
            continue;
        }
        r->line[r->lineLen] = '\0';
        if (r->lineLen == 0)
        {
            r->headersDone = true;
            if (r->status == 204 || r->status == 304 || (!r->chunked && r->contentLength == 0))
                r->ended = true;                    // no body
            else if (r->chunked)
                r->remaining = -1;
            else if (r->contentLength > 0)
                r->remaining = r->contentLength;
            else
                r->closeDelimited = true;
        }
        else
            HeaderLine(r, r->line);
        r->lineLen = 0;
    }
    if (r->headersDone && !r->ended && i < length)
        Body(r, data + i, length - i);
}

// Result of one round trip on the open connection.
enum { TRIP_OK = 0, TRIP_FAILED, TRIP_DEAD };   // DEAD: nothing came back at all (a stale connection)

static int RoundTrip(const char *host, const char *path, const char *authorization, HttpBodyFn onBody, void *user,
                     int *status, bool *reusable)
{
    int ret;

    *status = 0;
    *reusable = false;
    size_t capacity = 1024 + strlen(authorization);
    char *request = malloc(capacity);
    if (request == NULL)
        return TRIP_FAILED;
    int len = snprintf(request, capacity,
                       "GET %s HTTP/1.1\r\nHost: %s\r\nAuthorization: %s\r\n"
                       "User-Agent: Mozilla/5.0 (Nintendo 3DS) TriCord-Notifier/1.0\r\n"
                       "Accept: application/json\r\nAccept-Encoding: identity\r\nConnection: keep-alive\r\n\r\n",
                       path, host, authorization);
    bool sentAll = true;
    for (int sent = 0; sent < len;)
    {
        ret = mbedtls_ssl_write(&g_conn.ssl, (const unsigned char *)request + sent, (size_t)(len - sent));
        if (ret > 0)
            sent += ret;
        else if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
        {
            sentAll = false;
            break;
        }
    }
    memset(request, 0, capacity);   // it held the token
    free(request);
    if (!sentAll)
        return TRIP_DEAD;

    Response r;
    memset(&r, 0, sizeof(r));
    r.onBody = onBody;
    r.user = user;
    r.contentLength = -1;
    bool gotBytes = false;
    bool eof = false;
    while (!r.ended)
    {
        ret = mbedtls_ssl_read(&g_conn.ssl, g_conn.buffer, RECV_BUFFER_SIZE);
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (ret <= 0)
        {
            eof = true;     // closed, or an error / timeout
            break;
        }
        gotBytes = true;
        Feed(&r, (const char *)g_conn.buffer, (size_t)ret);
    }
    if (!gotBytes)
        return TRIP_DEAD;
    *status = r.status;
    // A body that ends with the connection is complete; any other early end is a broken answer.
    if (!r.ended && !(eof && r.headersDone && r.closeDelimited))
        return TRIP_FAILED;
    *reusable = r.ended && !eof && !r.closeAfter && !r.closeDelimited;
    return TRIP_OK;
}

int Https_Get(const char *host, const char *path, const char *authorization, HttpBodyFn onBody, void *user)
{
    int status = 0;

    // A connection to another host, or one the server closed: start over (a stale one shows up as "nothing
    // came back": one retry on a fresh connection).
    if (g_conn.open && strcmp(g_conn.host, host) != 0)
        ConnFree();
    for (int attempt = 0; attempt < 2; attempt++)
    {
        bool reused = g_conn.open;
        if (!reused)
        {
            int opened = ConnOpen(host, true);
            if (opened == OPEN_TLS_FAILED && g_haveSession)
            {
                // The saved session may be what failed: once more with a full handshake.
                g_haveSession = false;
                opened = ConnOpen(host, false);
            }
            if (opened != OPEN_OK)
                return 0;
        }
        bool reusable = false;
        int trip = RoundTrip(host, path, authorization, onBody, user, &status, &reusable);
        if (trip == TRIP_DEAD && reused)
        {
            ConnFree();
            status = 0;
            continue;
        }
        if (!reusable)
            ConnFree();
        if (trip != TRIP_OK && status == 0)
            Log("https %s: no answer", host);
        return trip == TRIP_FAILED && status == 200 ? 0 : status;
    }
    return 0;
}
