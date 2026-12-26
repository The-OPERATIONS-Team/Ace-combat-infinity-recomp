#include "game_http.h"
#include "config.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>

#define HTTP_NO_MEMORY        0x80710003u
#define HTTP_INSUFFICIENT     0x80710006u
#define HTTP_INVALID_URI      0x80710007u
#define HTTP_INVALID_TRANS    0x80710011u
#define HTTP_NO_LENGTH        0x80710017u
#define HTTP_NETWORK_ERROR    0x80710020u
#define HTTP_INVALID_VALUE    0x80710027u

enum { TRANSACTION_COUNT = 32 };

typedef struct {
    uint32_t id;
    HINTERNET request;
    uint32_t length, sent;
    DWORD status;
    int started;
    char method[16];
    char path[2048];
} HttpTransaction;

typedef struct {
    SRWLOCK lock;
    HttpTransaction tx;
} HttpSlot;

static HttpSlot slots[TRANSACTION_COUNT];
static LONG next_generation;
static INIT_ONCE origin_once = INIT_ONCE_STATIC_INIT;
static HINTERNET connection;
static DWORD request_flags;
static char base_path[512];

static BOOL CALLBACK init_origin(PINIT_ONCE once, PVOID param, PVOID* context)
{
    (void)once;
    (void)context;
    wchar_t url[2048], host[256], path[512];
    URL_COMPONENTS parts = {
        .dwStructSize = sizeof(parts), .lpszHostName = host, .dwHostNameLength = ARRAYSIZE(host),
        .dwUserNameLength = (DWORD)-1, .dwPasswordLength = (DWORD)-1,
        .lpszUrlPath = path, .dwUrlPathLength = ARRAYSIZE(path),
        .dwExtraInfoLength = (DWORD)-1,
    };
    const char* value = param;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, url, ARRAYSIZE(url)) ||
        !WinHttpCrackUrl(url, 0, 0, &parts) ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) ||
        !parts.dwHostNameLength || !parts.nPort || wcschr(url, L'@') ||
        parts.dwExtraInfoLength ||
        (parts.dwUrlPathLength && (path[0] != L'/' || wcsstr(path, L"//") || wcspbrk(path, L"\\\r\n#")))) {
        fprintf(stderr, "[HTTP] Set [GameServer] Url to an HTTP or HTTPS base URL.\n");
        return TRUE;
    }
    base_path[0] = '\0';
    if (parts.dwUrlPathLength > 1 || (parts.dwUrlPathLength == 1 && path[0] != L'/')) {
        while (parts.dwUrlPathLength && path[parts.dwUrlPathLength - 1] == L'/')
            path[--parts.dwUrlPathLength] = L'\0';
        if (parts.dwUrlPathLength &&
            !WideCharToMultiByte(CP_UTF8, 0, path, (int)parts.dwUrlPathLength + 1,
                                 base_path, sizeof(base_path), NULL, NULL)) {
            fprintf(stderr, "[HTTP] Set [GameServer] Url to an HTTP or HTTPS base URL.\n");
            return TRUE;
        }
    }
    const char* proxy = config_get("GameServer", "UseSystemProxy");
    int use_proxy = proxy && !strcmp(proxy, "1");
    DWORD access = use_proxy ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY;
    HINTERNET session = WinHttpOpen(L"ACI-CN-Recomp", access,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session && WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000)) {
        connection = WinHttpConnect(session, host, parts.nPort, 0);
    }
    if (!connection) {
        fprintf(stderr, "[HTTP] Could not initialize WinHTTP (%lu).\n", GetLastError());
        if (session) WinHttpCloseHandle(session);
        return TRUE;
    }
    if (parts.nScheme == INTERNET_SCHEME_HTTPS) request_flags |= WINHTTP_FLAG_SECURE;
    fprintf(stderr, "[HTTP] Game server %s (%s)\n", value, use_proxy ? "system proxy" : "direct");
    return TRUE;
}

static int guest_range(uint64_t size, uint32_t address, uint32_t length)
{
    return address && (uint64_t)address + length <= size;
}

static const char* guest_string(const uint8_t* base, uint64_t size, uint32_t address, size_t limit)
{
    if (!guest_range(size, address, 1)) return NULL;
    if (size - address < limit) limit = (size_t)(size - address);
    const char* text = (const char*)base + address;
    return memchr(text, 0, limit) ? text : NULL;
}

static uint32_t network_error(const HttpTransaction* tx)
{
    DWORD error = GetLastError();
    fprintf(stderr, "[HTTP] %s %.*s failed (WinHTTP %lu).\n", tx->method,
            (int)strcspn(tx->path, "?"), tx->path, error);
    return HTTP_NETWORK_ERROR;
}

static uint32_t create_transaction(uint8_t* base, uint64_t size, uint32_t out,
                                   uint32_t method_ptr, uint32_t uri)
{
    if (!guest_range(size, out, 4) || !guest_range(size, uri, 24)) return HTTP_INVALID_VALUE;
    const char* method = guest_string(base, size, method_ptr, sizeof(slots[0].tx.method));
    const char* path = guest_string(base, size, PPU_LW(base, uri + 16), sizeof(slots[0].tx.path));
    if (!method || !*method || !path || *path != '/' || path[1] == '/' ||
        strpbrk(path, "\\\r\n#")) return HTTP_INVALID_URI;
    char full_path[sizeof(slots[0].tx.path)];
    int full_len = snprintf(full_path, sizeof(full_path), "%s%s", base_path, path);
    if (full_len <= 0 || (size_t)full_len >= sizeof(full_path)) return HTTP_INVALID_URI;
    wchar_t wide_method[ARRAYSIZE(slots[0].tx.method)], wide_path[ARRAYSIZE(slots[0].tx.path)];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, method, -1, wide_method, ARRAYSIZE(wide_method)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full_path, -1, wide_path, ARRAYSIZE(wide_path)))
        return HTTP_INVALID_URI;
    for (unsigned i = 0; i < ARRAYSIZE(slots); i++) {
        HttpSlot* slot = &slots[i];
        if (!TryAcquireSRWLockExclusive(&slot->lock)) continue;
        if (slot->tx.id) {
            ReleaseSRWLockExclusive(&slot->lock);
            continue;
        }
        HttpTransaction* tx = &slot->tx;
        strcpy_s(tx->method, sizeof(tx->method), method);
        strcpy_s(tx->path, sizeof(tx->path), full_path);
        tx->request = WinHttpOpenRequest(connection, wide_method, wide_path, NULL,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         request_flags);
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        if (!tx->request || !WinHttpSetOption(tx->request, WINHTTP_OPTION_DISABLE_FEATURE,
                                               &disabled, sizeof(disabled))) {
            uint32_t error = network_error(tx);
            if (tx->request) WinHttpCloseHandle(tx->request);
            *tx = (HttpTransaction){0};
            ReleaseSRWLockExclusive(&slot->lock);
            return error;
        }
        tx->id = (uint32_t)InterlockedIncrement(&next_generation) * TRANSACTION_COUNT + i;
        PPU_STW(base, out, tx->id);
        ReleaseSRWLockExclusive(&slot->lock);
        return 0;
    }
    return HTTP_NO_MEMORY;
}

static uint32_t request_header(HttpTransaction* tx, uint8_t* base, uint64_t size,
                               uint32_t header, int replace)
{
    if (!guest_range(size, header, 8) || tx->started) return HTTP_INVALID_VALUE;
    const char* key = guest_string(base, size, PPU_LW(base, header), 256);
    const char* value = guest_string(base, size, PPU_LW(base, header + 4), 4096);
    if (!key || !*key || !value || strpbrk(key, ":\r\n") || strpbrk(value, "\r\n"))
        return HTTP_INVALID_VALUE;
    /* WinHTTP supplies the configured origin and upload framing. */
    if (!_stricmp(key, "Host") || !_stricmp(key, "Content-Length") ||
        !_stricmp(key, "Transfer-Encoding") || !_stricmp(key, "Connection")) return 0;
    wchar_t line[256 + 4096 + 4];
    if (swprintf_s(line, ARRAYSIZE(line), L"%hs: %hs", key, value) < 0)
        return HTTP_INVALID_VALUE;
    DWORD mode = WINHTTP_ADDREQ_FLAG_ADD;
    if (replace) mode |= WINHTTP_ADDREQ_FLAG_REPLACE;
    return WinHttpAddRequestHeaders(tx->request, line, (DWORD)-1, mode) ? 0 : network_error(tx);
}

static uint32_t send_request(HttpTransaction* tx, uint8_t* base, uint64_t size,
                             uint32_t data, uint32_t count, uint32_t sent_out)
{
    if ((count && !guest_range(size, data, count)) ||
        (sent_out && !guest_range(size, sent_out, 4)) || tx->status) return HTTP_INVALID_VALUE;
    DWORD sent = count;
    if (!tx->started) {
        if (!tx->length) tx->length = count;
        if (count > tx->length) return HTTP_INVALID_VALUE;
        if (!WinHttpSendRequest(tx->request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                count ? base + data : NULL, count, tx->length, 0)) {
            if (GetLastError() != ERROR_WINHTTP_CONNECTION_ERROR || tx->length != 0 ||
                (strcmp(tx->method, "GET") && strcmp(tx->method, "HEAD")) ||
                !WinHttpSendRequest(tx->request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    count ? base + data : NULL, count, tx->length, 0))
                return network_error(tx);
        }
        tx->started = 1;
    } else if (count) {
        if (count > tx->length - tx->sent) return HTTP_INVALID_VALUE;
        if (!WinHttpWriteData(tx->request, base + data, count, &sent)) return network_error(tx);
    }
    tx->sent += sent;
    if (sent_out) PPU_STW(base, sent_out, sent);
    return 0;
}

static uint32_t receive_headers(HttpTransaction* tx)
{
    if (tx->status) return 0;
    if (!tx->started || tx->sent != tx->length) return HTTP_INVALID_VALUE;
    DWORD length = sizeof(tx->status);
    if (!WinHttpReceiveResponse(tx->request, NULL) ||
        !WinHttpQueryHeaders(tx->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             NULL, &tx->status, &length, NULL)) return network_error(tx);
    fprintf(stderr, "[HTTP] %s %.*s -> %lu\n", tx->method,
            (int)strcspn(tx->path, "?"), tx->path, tx->status);
    return 0;
}

static uint32_t response_headers(HttpTransaction* tx, PPUContext* ctx, uint8_t* base, uint64_t size)
{
    uint32_t out = (uint32_t)ctx->r[4], count_out = (uint32_t)ctx->r[5];
    uint32_t pool = (uint32_t)ctx->r[6], capacity = (uint32_t)ctx->r[7], required = (uint32_t)ctx->r[8];
    if ((out && !guest_range(size, out, 4)) || (count_out && !guest_range(size, count_out, 4)) ||
        (required && !guest_range(size, required, 4))) return HTTP_INVALID_VALUE;
    DWORD bytes = 0;
    WinHttpQueryHeaders(tx->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, NULL, &bytes, NULL);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return network_error(tx);
    wchar_t* raw = malloc(bytes);
    if (!raw) return HTTP_NO_MEMORY;
    if (!WinHttpQueryHeaders(tx->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, raw, &bytes, NULL)) {
        uint32_t error = network_error(tx);
        free(raw);
        return error;
    }
    int utf8_bytes = WideCharToMultiByte(CP_UTF8, 0, raw, -1, NULL, 0, NULL, NULL);
    char* headers = utf8_bytes ? malloc(utf8_bytes) : NULL;
    if (headers) WideCharToMultiByte(CP_UTF8, 0, raw, -1, headers, utf8_bytes, NULL, NULL);
    free(raw);
    if (!headers) return HTTP_NO_MEMORY;

    /* The guest pool starts with CellHttpHeader pairs, then their strings. */
    uint32_t count = 0, strings_size = 0;
    char* first = strstr(headers, "\r\n");
    first = first ? first + 2 : headers + strlen(headers);
    for (const char* line = first; *line && *line != '\r';) {
        const char* end = strstr(line, "\r\n");
        if (!end) break;
        const char* colon = memchr(line, ':', end - line);
        if (colon) {
            const char* value = colon + 1;
            while (value < end && (*value == ' ' || *value == '\t')) value++;
            strings_size += (uint32_t)(colon - line + end - value + 2);
            count++;
        }
        line = end + 2;
    }
    uint32_t need = count * 8 + strings_size, result = 0;
    if (required) PPU_STW(base, required, need);
    if (pool && capacity >= need && guest_range(size, pool, need)) {
        uint32_t entry = pool, strings = pool + count * 8;
        char* save = NULL;
        for (char* line = strtok_s(first, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            char* colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            const char* value = colon + 1 + strspn(colon + 1, " \t");
            uint32_t key_length = (uint32_t)strlen(line) + 1;
            uint32_t value_length = (uint32_t)strlen(value) + 1;
            memcpy(base + strings, line, key_length);
            memcpy(base + strings + key_length, value, value_length);
            PPU_STW(base, entry, strings);
            PPU_STW(base, entry + 4, strings + key_length);
            entry += 8;
            strings += key_length + value_length;
        }
        if (out) PPU_STW(base, out, pool);
        if (count_out) PPU_STW(base, count_out, count);
    } else if (pool) {
        result = HTTP_INSUFFICIENT;
    }
    free(headers);
    return result;
}

static uint32_t transaction_call(HttpTransaction* tx, const char* name, PPUContext* ctx,
                                 uint8_t* base, uint64_t size)
{
    uint32_t arg = (uint32_t)ctx->r[4];
    if (!strcmp(name, "cellHttpDestroyTransaction") || !strcmp(name, "cellHttpTransactionCloseConnection") ||
        !strcmp(name, "cellHttpTransactionAbortConnection")) {
        if (tx->request) WinHttpCloseHandle(tx->request);
        tx->request = NULL;
        if (!strcmp(name, "cellHttpDestroyTransaction")) *tx = (HttpTransaction){0};
        return 0;
    }
    if (!tx->request) return HTTP_INVALID_TRANS;
    if (!strcmp(name, "cellHttpRequestSetContentLength")) {
        if (tx->started || ctx->r[4] >= UINT32_MAX) return HTTP_INVALID_VALUE;
        tx->length = arg;
        return 0;
    }
    if (!strcmp(name, "cellHttpRequestSetHeader") || !strcmp(name, "cellHttpRequestAddHeader"))
        return request_header(tx, base, size, arg, !strcmp(name, "cellHttpRequestSetHeader"));
    if (!strcmp(name, "cellHttpSendRequest"))
        return send_request(tx, base, size, arg, (uint32_t)ctx->r[5], (uint32_t)ctx->r[6]);
    if (!strncmp(name, "cellHttpRequest", 15) || !strncmp(name, "cellHttpTransaction", 19))
        return 0;

    uint32_t error = receive_headers(tx);
    if (error) return error;
    if (!strcmp(name, "cellHttpResponseGetStatusCode")) {
        if (!guest_range(size, arg, 4)) return HTTP_INVALID_VALUE;
        PPU_STW(base, arg, tx->status);
    } else if (!strcmp(name, "cellHttpResponseGetContentLength")) {
        if (!guest_range(size, arg, 8)) return HTTP_INVALID_VALUE;
        wchar_t text[32];
        DWORD bytes = sizeof(text);
        if (!WinHttpQueryHeaders(tx->request, WINHTTP_QUERY_CONTENT_LENGTH, NULL, text, &bytes, NULL))
            return GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND ? HTTP_NO_LENGTH : network_error(tx);
        PPU_STD(base, arg, _wcstoui64(text, NULL, 10));
    } else if (!strcmp(name, "cellHttpResponseGetAllHeaders")) {
        return response_headers(tx, ctx, base, size);
    } else if (!strcmp(name, "cellHttpRecvResponse")) {
        DWORD bytes = 0, capacity = (uint32_t)ctx->r[5];
        uint32_t received = (uint32_t)ctx->r[6];
        if ((capacity && !guest_range(size, arg, capacity)) ||
            (received && !guest_range(size, received, 4))) return HTTP_INVALID_VALUE;
        if (capacity && !WinHttpReadData(tx->request, base + arg, capacity, &bytes)) return network_error(tx);
        if (received) PPU_STW(base, received, bytes);
    }
    return 0;
}

int game_http_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size)
{
    const char* origin = config_get("GameServer", "Url");
    if (!origin) return 0;
    if (!strcmp(name, "cellHttpInit")) {
        InitOnceExecuteOnce(&origin_once, init_origin, (void*)origin, NULL);
        ctx->r[3] = connection ? 0 : HTTP_INVALID_URI;
        return 1;
    }
    if (!strcmp(name, "cellHttpCreateTransaction")) {
        InitOnceExecuteOnce(&origin_once, init_origin, (void*)origin, NULL);
        ctx->r[3] = connection ? create_transaction(base, size, (uint32_t)ctx->r[3],
            (uint32_t)ctx->r[5], (uint32_t)ctx->r[6]) : HTTP_INVALID_URI;
        return 1;
    }
    if (strncmp(name, "cellHttpRequest", 15) && strncmp(name, "cellHttpResponse", 16) &&
        strncmp(name, "cellHttpTransaction", 19) && strcmp(name, "cellHttpDestroyTransaction") &&
        strcmp(name, "cellHttpSendRequest") && strcmp(name, "cellHttpRecvResponse")) return 0;

    uint32_t id = (uint32_t)ctx->r[3], result = HTTP_INVALID_TRANS;
    HttpSlot* slot = &slots[id % TRANSACTION_COUNT];
    AcquireSRWLockExclusive(&slot->lock);
    if (id && slot->tx.id == id) result = transaction_call(&slot->tx, name, ctx, base, size);
    ReleaseSRWLockExclusive(&slot->lock);
    ctx->r[3] = result;
    return 1;
}
