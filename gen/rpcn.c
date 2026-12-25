#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>
#include <bcrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rpcn.h"
#include "rpcn_password.h"
#include "game_p2p.h"
#include "config.h"

enum {
    RPCN_HEADER = 15, RPCN_PROTOCOL = 32, RPCN_BODY_MAX = 1024 * 1024 + 4096,
    RPCN_LOGIN = 0, RPCN_REQUEST_TICKET = 28, RPCN_GET_NETWORK_TIME = 37,
    RPCN_REPLY = 1, RPCN_NOTIFICATION = 2, RPCN_SERVER_INFO = 3,
    RPCN_IO_MS = 5000, RPCN_HEARTBEAT_MS = 5000,
    RPCN_RETRY_INTERVAL_MS = 1500, RPCN_RETRY_WINDOW_MS = 15000
};

typedef struct {
    SOCKET socket;
    CredHandle creds;
    CtxtHandle context;
    ULONG header_size, trailer_size, message_size;
    unsigned char cipher[32768], plain[16384];
    size_t cipher_size, plain_pos, plain_size;
    uint64_t request_id;
    ULONGLONG sign_in_deadline;
    int have_creds, have_context;
} RpcnConnection;

typedef struct {
    char host[256], port[6], npid[RPCN_NPID_SIZE], password[RPCN_PASSWORD_SIZE], token[256];
    unsigned char legacy_pin[32];
    int have_legacy_pin;
} RpcnConfig;

static SRWLOCK session_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE session_ready = CONDITION_VARIABLE_INIT;
static enum RpcnStatus status;
static RpcnProfile profile;
static uint64_t time_at_sync, clock_at_sync;
static struct {
    char service[256];
    unsigned char cookie[RPCN_COOKIE_MAX], data[RPCN_TICKET_MAX];
    size_t cookie_size;
    uint32_t size;
    int queued, pending, ready;
    int32_t result;
} ticket;

struct RpcnJob {
    struct RpcnJob* next;
    LONG references;
    unsigned command;
    size_t body_size, reply_capacity, reply_size;
    int done, received;
    unsigned char bytes[];
};

static RpcnJob* job_head;
static RpcnJob* job_tail;

enum { ROOM_NOTIFICATIONS = 32, ROOM_PACKET_MAX = 65536 };
typedef struct { uint8_t* data; size_t size; unsigned type; } Notification;
static Notification room_notifications[ROOM_NOTIFICATIONS];
static unsigned notification_read, notification_count;

int rpcn_room_notification(unsigned* type, void* bytes, size_t capacity, size_t* size)
{
    AcquireSRWLockExclusive(&session_lock);
    int ready = notification_count != 0;
    if (ready) {
        Notification* n = &room_notifications[notification_read];
        *type = n->type;
        *size = n->size <= capacity ? n->size : 0;
        if (*size) memcpy(bytes, n->data, *size);
        free(n->data);
        notification_read = (notification_read + 1) % ROOM_NOTIFICATIONS;
        notification_count--;
    }
    ReleaseSRWLockExclusive(&session_lock);
    return ready;
}

void rpcn_job_release(RpcnJob* job)
{
    if (job && InterlockedDecrement(&job->references) == 0)
        free(job);
}

RpcnJob* rpcn_submit(unsigned command, const void* body, size_t size, size_t reply_capacity)
{
    if (size > RPCN_BODY_MAX || reply_capacity > RPCN_BODY_MAX) return NULL;
    RpcnJob* job = malloc(sizeof(*job) + size + reply_capacity);
    if (!job) return NULL;
    *job = (RpcnJob){.references = 2, .command = command,
                    .body_size = size, .reply_capacity = reply_capacity};
    memcpy(job->bytes, body, size);

    AcquireSRWLockExclusive(&session_lock);
    if (status != RPCN_ONLINE) {
        ReleaseSRWLockExclusive(&session_lock);
        free(job);
        return NULL;
    }
    if (job_tail) job_tail->next = job;
    else job_head = job;
    job_tail = job;
    WakeAllConditionVariable(&session_ready);
    ReleaseSRWLockExclusive(&session_lock);
    return job;
}

int rpcn_job_result(RpcnJob* job, int wait, const unsigned char** reply, size_t* size)
{
    AcquireSRWLockExclusive(&session_lock);
    while (wait && !job->done)
        SleepConditionVariableSRW(&session_ready, &session_lock, INFINITE, 0);
    int done = job->done;
    *reply = job->received ? job->bytes + job->body_size : NULL;
    *size = job->received ? job->reply_size : 0;
    ReleaseSRWLockExclusive(&session_lock);
    return done;
}

static int config_string(const char* key, char* value, size_t size)
{
    const char* setting = config_get("RPCN", key);
    if (!setting) setting = "";
    size_t length = strlen(setting);
    if (length >= size) return 0;
    memcpy(value, setting, length + 1);
    return 1;
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int read_config(RpcnConfig* cfg)
{
    char pin[65];
    const char* password = config_get("RPCN", "Password");
    if (!config_string("Host", cfg->host, sizeof(cfg->host)) ||
        !config_string("Port", cfg->port, sizeof(cfg->port)) ||
        !config_string("NpId", cfg->npid, sizeof(cfg->npid)) ||
        !config_string("Token", cfg->token, sizeof(cfg->token)) ||
        !config_string("CertSha256", pin, sizeof(pin)) ||
        !cfg->host[0] || !cfg->npid[0] || !password) return 0;

    if (!cfg->port[0]) memcpy(cfg->port, "31313", sizeof(cfg->port));
    char* end;
    unsigned long port = strtoul(cfg->port, &end, 10);
    if (*end || !port || port > 65535 || strspn(cfg->port, "0123456789") != strlen(cfg->port))
        return 0;
    snprintf(cfg->port, sizeof(cfg->port), "%lu", port);
    if (pin[0]) {
        if (strlen(pin) != 64) return 0;
        for (unsigned i = 0; i < sizeof(cfg->legacy_pin); i++) {
            int hi = hex_digit(pin[i * 2]), lo = hex_digit(pin[i * 2 + 1]);
            if (hi < 0 || lo < 0) return 0;
            cfg->legacy_pin[i] = (unsigned char)((hi << 4) | lo);
        }
        cfg->have_legacy_pin = 1;
    }
    rpcn_derive_password(password, cfg->password);
    return 1;
}

static ULONGLONG io_deadline(const RpcnConnection* conn)
{
    ULONGLONG end = GetTickCount64() + RPCN_IO_MS;
    return conn->sign_in_deadline && conn->sign_in_deadline < end ? conn->sign_in_deadline : end;
}

static ADDRINFOEXW* resolve_host(const RpcnConfig* cfg, ULONGLONG end)
{
    wchar_t host[ARRAYSIZE(cfg->host)], port[ARRAYSIZE(cfg->port)];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cfg->host, -1, host, ARRAYSIZE(host)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cfg->port, -1, port, ARRAYSIZE(port)))
        return NULL;
    ADDRINFOEXW hints = {0}, *addresses = NULL;
    /* RPCN P2P/SIGN registration and Matching2 endpoints require IPv4. */
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    OVERLAPPED overlapped = {.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)};
    if (!overlapped.hEvent) return NULL;
    HANDLE query = NULL;
    int rc = GetAddrInfoExW(host, port, NS_DNS, NULL, &hints, &addresses,
                           NULL, &overlapped, NULL, &query);
    if (rc == WSA_IO_PENDING) {
        ULONGLONG now = GetTickCount64();
        if (WaitForSingleObject(overlapped.hEvent, now < end ? (DWORD)(end - now) : 0) != WAIT_OBJECT_0) {
            GetAddrInfoExCancel(&query);
            WaitForSingleObject(overlapped.hEvent, INFINITE);
        }
        rc = GetAddrInfoExOverlappedResult(&overlapped);
    }
    CloseHandle(overlapped.hEvent);
    if (!rc) return addresses;
    if (addresses) FreeAddrInfoExW(addresses);
    return NULL;
}

static SOCKET connect_socket(const RpcnConnection* conn, const RpcnConfig* cfg)
{
    ULONGLONG end = io_deadline(conn);
    ADDRINFOEXW* addresses = resolve_host(cfg, end);
    if (!addresses) return INVALID_SOCKET;
    SOCKET connected = INVALID_SOCKET;
    for (const ADDRINFOEXW* a = addresses; a && GetTickCount64() < end; a = a->ai_next) {
        SOCKET s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        u_long nonblocking = 1;
        if (ioctlsocket(s, FIONBIO, &nonblocking) != 0) {
            closesocket(s);
            continue;
        }
        int rc = connect(s, a->ai_addr, (int)a->ai_addrlen);
        if (rc != 0 && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable, failed;
            FD_ZERO(&writable);
            FD_SET(s, &writable);
            failed = writable;
            ULONGLONG now = GetTickCount64(), left = now < end ? end - now : 0;
            struct timeval timeout = {(long)(left / 1000), (long)(left % 1000) * 1000};
            if (select(0, NULL, &writable, &failed, &timeout) > 0 && FD_ISSET(s, &writable)) {
                int error, size = sizeof(error);
                if (!getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&error, &size) && !error)
                    rc = 0;
            }
        }
        nonblocking = 0;
        DWORD timeout = RPCN_IO_MS;
        if (rc == 0 && !ioctlsocket(s, FIONBIO, &nonblocking) &&
            !setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout)) &&
            !setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout))) {
            connected = s;
            break;
        }
        closesocket(s);
    }
    FreeAddrInfoExW(addresses);
    return connected;
}

static int socket_send(SOCKET socket, const void* bytes, size_t size, ULONGLONG deadline)
{
    const char* data = bytes;
    while (size) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return 0;
        DWORD timeout = (DWORD)(deadline - now);
        if (setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout))) return 0;
        int written = send(socket, data, (int)size, 0);
        if (written <= 0) return 0;
        data += written;
        size -= (size_t)written;
    }
    return 1;
}

static int tls_receive(RpcnConnection* conn, ULONGLONG deadline)
{
    if (conn->cipher_size == sizeof(conn->cipher)) return 0;
    ULONGLONG now = GetTickCount64();
    if (now >= deadline) return 0;
    DWORD timeout = (DWORD)(deadline - now);
    if (setsockopt(conn->socket, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout)))
        return 0;
    int n = recv(conn->socket, (char*)conn->cipher + conn->cipher_size,
                 (int)(sizeof(conn->cipher) - conn->cipher_size), 0);
    if (n <= 0) return 0;
    conn->cipher_size += (size_t)n;
    return 1;
}

static void tls_keep_extra(RpcnConnection* conn, const SecBuffer* buffers, unsigned count)
{
    size_t extra = 0;
    for (unsigned i = 0; i < count; i++) {
        if (buffers[i].BufferType == SECBUFFER_EXTRA) extra = buffers[i].cbBuffer;
    }
    if (extra && extra <= conn->cipher_size)
        memmove(conn->cipher, conn->cipher + conn->cipher_size - extra, extra);
    conn->cipher_size = extra;
}

static int sha256(const void* data, DWORD length, unsigned char hash[32])
{
    DWORD size = 32;
    return CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, NULL, data, length, hash, &size) && size == 32;
}

static int trust_path(const RpcnConfig* cfg, wchar_t directory[MAX_PATH], wchar_t file[MAX_PATH])
{
    static const wchar_t hex[] = L"0123456789abcdef";
    char endpoint[sizeof(cfg->host) + sizeof(cfg->port)];
    int length = snprintf(endpoint, sizeof(endpoint), "%s:%s", cfg->host, cfg->port);
    if (length < 0 || (size_t)length >= sizeof(endpoint)) return 0;
    for (int i = 0; i < length; i++)
        if (endpoint[i] >= 'A' && endpoint[i] <= 'Z') endpoint[i] += 'a' - 'A';
    unsigned char hash[32];
    if (!sha256(endpoint, (DWORD)length, hash)) return 0;
    wchar_t key[65];
    for (size_t i = 0; i < sizeof(hash); i++) {
        key[i * 2] = hex[hash[i] >> 4];
        key[i * 2 + 1] = hex[hash[i] & 15];
    }
    key[64] = 0;

    DWORD path_length = GetModuleFileNameW(NULL, directory, MAX_PATH);
    if (!path_length || path_length >= MAX_PATH) return 0;
    wchar_t* name = wcsrchr(directory, L'\\');
    if (!name || wcscpy_s(name + 1, MAX_PATH - (name + 1 - directory), L"rpcn-trust")) return 0;
    return swprintf_s(file, MAX_PATH, L"%ls\\%ls.sha256", directory, key) >= 0;
}

/* A missing record is distinct from a changed certificate or an unreadable record. */
static int read_trust(const wchar_t* path, const unsigned char hash[32])
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    unsigned char stored[33];
    DWORD size;
    int match = ReadFile(file, stored, sizeof(stored), &size, NULL) && size == 32 && !memcmp(stored, hash, 32);
    CloseHandle(file);
    return match ? 1 : -1;
}

static int save_trust(const wchar_t* directory, const wchar_t* path, const unsigned char hash[32])
{
    if (!CreateDirectoryW(directory, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    wchar_t temporary[MAX_PATH];
    if (!GetTempFileNameW(directory, L"rpc", 0, temporary)) return 0;
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    int written = 0;
    if (file != INVALID_HANDLE_VALUE) {
        DWORD size;
        written = WriteFile(file, hash, 32, &size, NULL) && size == 32 && FlushFileBuffers(file);
        CloseHandle(file);
    }
    if (written && MoveFileExW(temporary, path, MOVEFILE_WRITE_THROUGH)) return 1;
    DeleteFileW(temporary);
    return read_trust(path, hash) == 1;
}

static int validate_chain(PCCERT_CONTEXT cert, const char* target, int* self_signed)
{
    wchar_t host[256];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, host, ARRAYSIZE(host))) return 0;
    LPSTR usage = szOID_PKIX_KP_SERVER_AUTH;
    CERT_CHAIN_PARA params = {.cbSize = sizeof(params),
        .RequestedUsage = {.dwType = USAGE_MATCH_TYPE_AND, .Usage = {1, &usage}}};
    PCCERT_CHAIN_CONTEXT chain;
    if (!CertGetCertificateChain(NULL, cert, NULL, cert->hCertStore, &params,
                                 CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, NULL, &chain))
        return 0;
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = {.cbSize = sizeof(ssl), .dwAuthType = AUTHTYPE_SERVER,
                                            .pwszServerName = host};
    CERT_CHAIN_POLICY_PARA policy = {.cbSize = sizeof(policy), .pvExtraPolicyPara = &ssl};
    CERT_CHAIN_POLICY_STATUS result = {.cbSize = sizeof(result)};
    int ok = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &result) &&
             result.dwError == 0;
    *self_signed = chain->cChain == 1 && chain->rgpChain[0]->cElement == 1 &&
        chain->TrustStatus.dwErrorStatus == CERT_TRUST_IS_UNTRUSTED_ROOT &&
        (chain->rgpChain[0]->rgpElement[0]->TrustStatus.dwInfoStatus & CERT_TRUST_IS_SELF_SIGNED) &&
        CryptVerifyCertificateSignatureEx(0, cert->dwCertEncodingType, CRYPT_VERIFY_CERT_SIGN_SUBJECT_CERT,
            (void*)cert, CRYPT_VERIFY_CERT_SIGN_ISSUER_CERT, (void*)cert, 0, NULL);
    CertFreeCertificateChain(chain);
    return ok;
}

static int tls_verify_certificate(RpcnConnection* conn, const RpcnConfig* cfg)
{
    PCCERT_CONTEXT cert = NULL;
    if (QueryContextAttributesA(&conn->context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert) != SEC_E_OK)
        return 0;
    int ok = 0;
    unsigned char hash[32];
    wchar_t directory[MAX_PATH], path[MAX_PATH];
    if (CertVerifyTimeValidity(NULL, cert->pCertInfo) ||
        !sha256(cert->pbCertEncoded, cert->cbCertEncoded, hash) ||
        !trust_path(cfg, directory, path)) goto done;

    int stored = read_trust(path, hash);
    if (stored < 0) {
        fprintf(stderr, "[RPCN] Certificate changed or trust record is unreadable: %ls\n", path);
        goto done;
    }
    if (stored) {
        ok = 1;
        goto done;
    }

    int self_signed = 0;
    if (cfg->have_legacy_pin) {
        if (memcmp(cfg->legacy_pin, hash, sizeof(hash))) {
            fprintf(stderr, "[RPCN] Certificate differs from the previous configuration fingerprint.\n");
            goto done;
        }
    } else if (validate_chain(cert, cfg->host, &self_signed)) {
        ok = 1;
        goto done;
    } else if (!self_signed) {
        goto done;
    }
    ok = save_trust(directory, path, hash);
    if (ok) fprintf(stderr, "[RPCN] Saved the server certificate fingerprint: %ls\n", path);
    else fprintf(stderr, "[RPCN] Could not persist the server certificate fingerprint: %ls\n", path);

done:
    CertFreeCertificateContext(cert);
    return ok;
}

static int tls_connect(RpcnConnection* conn, const RpcnConfig* cfg)
{
    conn->socket = connect_socket(conn, cfg);
    if (conn->socket == INVALID_SOCKET) return 0;

    SCHANNEL_CRED cfg_tls = {0};
    cfg_tls.dwVersion = SCHANNEL_CRED_VERSION;
    cfg_tls.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
    cfg_tls.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO | SCH_CRED_MANUAL_CRED_VALIDATION;
    TimeStamp expiry;
    if (AcquireCredentialsHandleA(NULL, UNISP_NAME_A, SECPKG_CRED_OUTBOUND, NULL,
                                 &cfg_tls, NULL, NULL, &conn->creds, &expiry) != SEC_E_OK)
        return 0;
    conn->have_creds = 1;

    ULONG attrs;
    const ULONG flags = ISC_REQ_STREAM | ISC_REQ_CONFIDENTIALITY |
                        ISC_REQ_INTEGRITY | ISC_REQ_ALLOCATE_MEMORY;
    ULONGLONG deadline = io_deadline(conn);
    while (GetTickCount64() < deadline) {
        SecBuffer in[2] = {{(ULONG)conn->cipher_size, SECBUFFER_TOKEN, conn->cipher},
                           {0, SECBUFFER_EMPTY, NULL}};
        SecBuffer out = {0, SECBUFFER_TOKEN, NULL};
        SecBufferDesc input = {SECBUFFER_VERSION, 2, in};
        SecBufferDesc output = {SECBUFFER_VERSION, 1, &out};
        SECURITY_STATUS result = InitializeSecurityContextA(
            &conn->creds, conn->have_context ? &conn->context : NULL, (char*)cfg->host,
            flags, 0, SECURITY_NATIVE_DREP, conn->have_context ? &input : NULL, 0,
            &conn->context, &output, &attrs, &expiry);

        if (result == SEC_E_OK || result == SEC_I_CONTINUE_NEEDED)
            conn->have_context = 1;
        int sent = !out.cbBuffer || socket_send(conn->socket, out.pvBuffer, out.cbBuffer, deadline);
        if (out.pvBuffer) FreeContextBuffer(out.pvBuffer);
        if (!sent) return 0;

        if (result == SEC_E_INCOMPLETE_MESSAGE) {
            if (!tls_receive(conn, deadline)) return 0;
            continue;
        }
        if (result != SEC_E_OK && result != SEC_I_CONTINUE_NEEDED) return 0;
        tls_keep_extra(conn, in, 2);
        if (result == SEC_E_OK) {
            SecPkgContext_StreamSizes sizes;
            if (!tls_verify_certificate(conn, cfg)) {
                fprintf(stderr, "[RPCN] Server certificate validation failed.\n");
                return 0;
            }
            if (QueryContextAttributesA(&conn->context, SECPKG_ATTR_STREAM_SIZES, &sizes) != SEC_E_OK ||
                !sizes.cbMaximumMessage || sizes.cbMaximumMessage > sizeof(conn->plain) ||
                (uint64_t)sizes.cbHeader + sizes.cbTrailer + sizes.cbMaximumMessage > sizeof(conn->cipher))
                return 0;
            conn->header_size = sizes.cbHeader;
            conn->trailer_size = sizes.cbTrailer;
            conn->message_size = sizes.cbMaximumMessage;
            return 1;
        }
        if (!conn->cipher_size && !tls_receive(conn, deadline)) return 0;
    }
    return 0;
}

static int tls_send(RpcnConnection* conn, const void* bytes, size_t size, ULONGLONG deadline)
{
    const unsigned char* data = bytes;
    unsigned char record[32768];
    while (size) {
        ULONG amount = size < conn->message_size ? (ULONG)size : conn->message_size;
        memcpy(record + conn->header_size, data, amount);
        SecBuffer buffers[4] = {
            {conn->header_size, SECBUFFER_STREAM_HEADER, record},
            {amount, SECBUFFER_DATA, record + conn->header_size},
            {conn->trailer_size, SECBUFFER_STREAM_TRAILER, record + conn->header_size + amount},
            {0, SECBUFFER_EMPTY, NULL}
        };
        SecBufferDesc message = {SECBUFFER_VERSION, 4, buffers};
        if (EncryptMessage(&conn->context, 0, &message, 0) != SEC_E_OK ||
            !socket_send(conn->socket, record, buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer,
                         deadline))
            return 0;
        data += amount;
        size -= amount;
    }
    return 1;
}

static int tls_read(RpcnConnection* conn, void* bytes, size_t size, ULONGLONG deadline)
{
    unsigned char* data = bytes;
    while (size && GetTickCount64() < deadline) {
        if (conn->plain_pos < conn->plain_size) {
            size_t left = conn->plain_size - conn->plain_pos;
            size_t n = size < left ? size : left;
            memcpy(data, conn->plain + conn->plain_pos, n);
            conn->plain_pos += n;
            data += n;
            size -= n;
            continue;
        }
        if (!conn->cipher_size && !tls_receive(conn, deadline)) return 0;
        SecBuffer buffers[4] = {{(ULONG)conn->cipher_size, SECBUFFER_DATA, conn->cipher},
            {0, SECBUFFER_EMPTY, NULL}, {0, SECBUFFER_EMPTY, NULL}, {0, SECBUFFER_EMPTY, NULL}};
        SecBufferDesc message = {SECBUFFER_VERSION, 4, buffers};
        SECURITY_STATUS result = DecryptMessage(&conn->context, &message, 0, NULL);
        if (result == SEC_E_INCOMPLETE_MESSAGE) {
            if (!tls_receive(conn, deadline)) return 0;
            continue;
        }
        if (result != SEC_E_OK) return 0;
        conn->plain_size = conn->plain_pos = 0;
        for (unsigned i = 0; i < 4; i++) {
            if (buffers[i].BufferType == SECBUFFER_DATA && buffers[i].cbBuffer) {
                conn->plain_size = buffers[i].cbBuffer;
                if (conn->plain_size > sizeof(conn->plain)) return 0;
                memcpy(conn->plain, buffers[i].pvBuffer, conn->plain_size);
                break;
            }
        }
        tls_keep_extra(conn, buffers, 4);
    }
    return size == 0;
}

static uint64_t get_le(const unsigned char* bytes, unsigned size)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) v |= (uint64_t)bytes[i] << (8 * i);
    return v;
}

static void put_le(unsigned char* bytes, uint64_t v, unsigned size)
{
    for (unsigned i = 0; i < size; i++) bytes[i] = (unsigned char)(v >> (8 * i));
}

static int read_header(RpcnConnection* conn, unsigned char* header, ULONGLONG deadline)
{
    if (!tls_read(conn, header, RPCN_HEADER, deadline)) return 0;
    uint64_t length = get_le(header + 3, 4);
    return length >= RPCN_HEADER && length <= RPCN_HEADER + RPCN_BODY_MAX;
}

static int discard(RpcnConnection* conn, size_t length, ULONGLONG deadline)
{
    unsigned char bytes[4096];
    while (length) {
        size_t n = length < sizeof(bytes) ? length : sizeof(bytes);
        if (!tls_read(conn, bytes, n, deadline)) return 0;
        length -= n;
    }
    return 1;
}

static int receive_notification(RpcnConnection* conn, const uint8_t* header, ULONGLONG deadline)
{
    unsigned type = (unsigned)get_le(header + 1, 2);
    size_t size = (size_t)get_le(header + 3, 4) - RPCN_HEADER;
    if ((type > 4 && type != 12) || !size || size > ROOM_PACKET_MAX) return discard(conn, size, deadline);
    uint8_t* bytes = malloc(size);
    if (!bytes) return discard(conn, size, deadline);
    if (!tls_read(conn, bytes, size, deadline)) { free(bytes); return 0; }
    if (type == 12) { // SignalingHelper, independent of Matching2 room state
        signaling_helper(bytes, size);
        free(bytes);
        return 1;
    }
    AcquireSRWLockExclusive(&session_lock);
    if (notification_count < ROOM_NOTIFICATIONS) {
        unsigned at = (notification_read + notification_count++) % ROOM_NOTIFICATIONS;
        room_notifications[at] = (Notification){bytes, size, type};
    } else {
        free(bytes);
        fprintf(stderr, "[RPCN] Room notification queue full.\n");
    }
    ReleaseSRWLockExclusive(&session_lock);
    return 1;
}

static int read_idle_notification(RpcnConnection* conn)
{
    for (int i = 0; i < 16; i++) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(conn->socket, &readable);
        struct timeval timeout = {0};
        if (conn->plain_pos == conn->plain_size && !conn->cipher_size) {
            int ready = select(0, &readable, NULL, NULL, &timeout);
            if (ready <= 0) return ready == 0;
        }
        uint8_t header[RPCN_HEADER];
        ULONGLONG deadline = io_deadline(conn);
        if (!read_header(conn, header, deadline) || header[0] != RPCN_NOTIFICATION ||
            !receive_notification(conn, header, deadline)) return 0;
    }
    return 1;
}

static int request(RpcnConnection* conn, unsigned command, const void* body, size_t size,
                   void* reply, size_t capacity, size_t* reply_size)
{
    unsigned char packet[RPCN_HEADER];
    uint64_t id = ++conn->request_id;
    packet[0] = 0;
    put_le(packet + 1, command, 2);
    put_le(packet + 3, RPCN_HEADER + size, 4);
    put_le(packet + 7, id, 8);
    ULONGLONG deadline = io_deadline(conn);
    if (!tls_send(conn, packet, sizeof(packet), deadline) || !tls_send(conn, body, size, deadline)) return 0;
    while (read_header(conn, packet, deadline)) {
        size_t n = (size_t)get_le(packet + 3, 4) - RPCN_HEADER;
        if (packet[0] == RPCN_NOTIFICATION) {
            if (!receive_notification(conn, packet, deadline)) return 0;
            continue;
        }
        if (packet[0] != RPCN_REPLY || get_le(packet + 1, 2) != command ||
            get_le(packet + 7, 8) != id || !n || n > capacity) return 0;
        *reply_size = n;
        return tls_read(conn, reply, n, deadline);
    }
    return 0;
}

static int read_string(const unsigned char* data, size_t size, size_t* pos, char* out, size_t capacity)
{
    const unsigned char* end = memchr(data + *pos, 0, size - *pos);
    if (!end) return 0;
    size_t n = (size_t)(end - (data + *pos));
    size_t copy = n < capacity - 1 ? n : capacity - 1;
    memcpy(out, data + *pos, copy);
    out[copy] = '\0';
    *pos += n + 1;
    return 1;
}

static int login(RpcnConnection* conn, const RpcnConfig* cfg, RpcnProfile* info)
{
    unsigned char header[RPCN_HEADER], version[4];
    ULONGLONG deadline = io_deadline(conn);
    if (!read_header(conn, header, deadline) || header[0] != RPCN_SERVER_INFO ||
        get_le(header + 3, 4) != RPCN_HEADER + sizeof(version) ||
        !tls_read(conn, version, sizeof(version), deadline) || get_le(version, 4) != RPCN_PROTOCOL) {
        fprintf(stderr, "[RPCN] Expected server protocol %u.\n", RPCN_PROTOCOL);
        return 0;
    }

    unsigned char auth[sizeof(cfg->npid) + sizeof(cfg->password) + sizeof(cfg->token)];
    size_t npid_len = strlen(cfg->npid) + 1, password_len = strlen(cfg->password) + 1;
    size_t token_len = strlen(cfg->token) + 1;
    memcpy(auth, cfg->npid, npid_len);
    memcpy(auth + npid_len, cfg->password, password_len);
    memcpy(auth + npid_len + password_len, cfg->token, token_len);
    unsigned char* reply = malloc(RPCN_BODY_MAX);
    size_t size;
    int ok = reply && request(conn, RPCN_LOGIN, auth, npid_len + password_len + token_len,
                              reply, RPCN_BODY_MAX, &size);
    SecureZeroMemory(auth, sizeof(auth));
    if (ok && reply[0]) {
        fprintf(stderr, "[RPCN] Login rejected (result %u).\n", reply[0]);
        ok = 0;
    }
    if (ok) {
        size_t pos = 1;
        ok = read_string(reply, size, &pos, info->name, sizeof(info->name)) &&
             read_string(reply, size, &pos, info->avatar, sizeof(info->avatar)) &&
             size - pos >= 8;
        if (ok) {
            memcpy(info->npid, cfg->npid, npid_len);
            p2p_start(conn->socket, get_le(reply + pos, 8), info->npid);
        }
    }
    free(reply);
    return ok;
}

static int sync_time(RpcnConnection* conn)
{
    unsigned char reply[9];
    size_t size;
    if (!request(conn, RPCN_GET_NETWORK_TIME, NULL, 0, reply, sizeof(reply), &size) ||
        size != sizeof(reply) || reply[0]) return 0;
    uint64_t tick = get_le(reply + 1, 8);
    if (!tick) return 0;

    AcquireSRWLockExclusive(&session_lock);
    time_at_sync = tick;
    clock_at_sync = GetTickCount64();
    ReleaseSRWLockExclusive(&session_lock);
    return 1;
}

static int fetch_ticket(RpcnConnection* conn, const char* service, const void* cookie, size_t cookie_size)
{
    unsigned char body[sizeof(ticket.service) + 4 + RPCN_COOKIE_MAX];
    unsigned char reply[5 + RPCN_TICKET_MAX];
    size_t size = strlen(service) + 1, reply_size;
    memcpy(body, service, size);
    put_le(body + size, cookie_size, 4);
    memcpy(body + size + 4, cookie, cookie_size);

    int received = request(conn, RPCN_REQUEST_TICKET, body, size + 4 + cookie_size,
                           reply, sizeof(reply), &reply_size);
    SecureZeroMemory(body, sizeof(body));
    if (!received) {
        SecureZeroMemory(reply, sizeof(reply));
        return 0;
    }
    uint32_t length = 0;
    if (reply_size >= 5 && !reply[0] && get_le(reply + 1, 4) == reply_size - 5)
        length = (uint32_t)(reply_size - 5);

    AcquireSRWLockExclusive(&session_lock);
    SecureZeroMemory(ticket.cookie, sizeof(ticket.cookie));
    if (length) memcpy(ticket.data, reply + 5, length);
    ticket.size = length;
    ticket.result = length ? (int32_t)length : (int32_t)0x8002a201u;
    ticket.ready = 1;
    ticket.pending = 0;
    ReleaseSRWLockExclusive(&session_lock);
    SecureZeroMemory(reply, sizeof(reply));
    return 1;
}

static int run_session(const RpcnConfig* cfg, ULONGLONG retry_until)
{
    RpcnProfile info = {0};
    RpcnConnection conn = {.socket = INVALID_SOCKET, .sign_in_deadline = retry_until};
    int signed_in = 0;
    if (retry_until && GetTickCount64() >= retry_until) goto close;
    if (!tls_connect(&conn, cfg)) {
        fprintf(stderr, "[RPCN] Could not establish verified TLS (check host, port and certificate).\n");
        goto close;
    }
    if (!login(&conn, cfg, &info)) {
        fprintf(stderr, "[RPCN] Login failed.\n");
        goto close;
    }
    if (!sync_time(&conn)) {
        fprintf(stderr, "[RPCN] Network time unavailable.\n");
        goto close;
    }
    if (retry_until && GetTickCount64() >= retry_until) goto close;
    conn.sign_in_deadline = 0;
    AcquireSRWLockExclusive(&session_lock);
    profile = info;
    status = RPCN_ONLINE;
    signed_in = 1;
    ReleaseSRWLockExclusive(&session_lock);
    fprintf(stderr, "[RPCN] %s (protocol %u); network clock synchronized.\n",
            retry_until ? "Reconnected" : "Signed in", RPCN_PROTOCOL);

    for (;;) {
        p2p_tick();
        char service[sizeof(ticket.service)];
        unsigned char cookie[RPCN_COOKIE_MAX];
        size_t count = 0;
        AcquireSRWLockExclusive(&session_lock);
        if (!ticket.queued && !job_head)
            SleepConditionVariableSRW(&session_ready, &session_lock, 50, 0);
        int queued = ticket.queued;
        RpcnJob* job = NULL;
        if (queued) {
            memcpy(service, ticket.service, sizeof(service));
            count = ticket.cookie_size;
            memcpy(cookie, ticket.cookie, count);
            ticket.queued = 0;
        } else if (job_head) {
            job = job_head;
            job_head = job->next;
            if (!job_head) job_tail = NULL;
        }
        int refresh = GetTickCount64() - clock_at_sync >= RPCN_HEARTBEAT_MS;
        ReleaseSRWLockExclusive(&session_lock);
        if (queued) {
            int ok = fetch_ticket(&conn, service, cookie, count);
            SecureZeroMemory(cookie, sizeof(cookie));
            if (!ok) break;
        }
        if (job) {
            size_t reply_size = 0;
            int ok = InterlockedCompareExchange(&job->references, 0, 0) == 1 ||
                request(&conn, job->command, job->bytes, job->body_size,
                        job->bytes + job->body_size, job->reply_capacity, &reply_size);
            AcquireSRWLockExclusive(&session_lock);
            job->received = ok && reply_size;
            job->reply_size = reply_size;
            job->done = 1;
            WakeAllConditionVariable(&session_ready);
            ReleaseSRWLockExclusive(&session_lock);
            rpcn_job_release(job);
            if (!ok) break;
        }
        if (refresh && !sync_time(&conn)) break;
        if (!queued && !job && !read_idle_notification(&conn)) break;
    }
    fprintf(stderr, "[RPCN] Session disconnected.\n");

close:
    if (conn.have_context) DeleteSecurityContext(&conn.context);
    if (conn.have_creds) FreeCredentialsHandle(&conn.creds);
    if (conn.socket != INVALID_SOCKET) closesocket(conn.socket);
    p2p_stop();
    AcquireSRWLockExclusive(&session_lock);
    int retry = signed_in || GetTickCount64() < retry_until;
    if (retry) {
        if (ticket.pending) ticket.queued = 1;
    } else {
        if (ticket.pending) {
            ticket.ready = 1;
            ticket.result = (int32_t)0x8002aa0cu;
        }
        SecureZeroMemory(ticket.data, sizeof(ticket.data));
        SecureZeroMemory(ticket.cookie, sizeof(ticket.cookie));
        ticket.pending = ticket.queued = 0;
        ticket.size = 0;
    }
    status = retry ? RPCN_RECONNECTING : RPCN_FAILED;
    while (job_head) {
        RpcnJob* job = job_head;
        job_head = job->next;
        job->done = 1;
        rpcn_job_release(job);
    }
    job_tail = NULL;
    while (notification_count) {
        free(room_notifications[notification_read].data);
        notification_read = (notification_read + 1) % ROOM_NOTIFICATIONS;
        notification_count--;
    }
    WakeAllConditionVariable(&session_ready);
    ReleaseSRWLockExclusive(&session_lock);
    if (retry_until && !retry) fprintf(stderr, "[RPCN] Reconnect timed out.\n");
    return signed_in;
}

static DWORD WINAPI session_main(void* unused)
{
    (void)unused;
    RpcnConfig cfg = {0};
    WSADATA wsa;
    int winsock = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    if (winsock && read_config(&cfg)) {
        ULONGLONG retry_until = 0;
        for (;;) {
            if (run_session(&cfg, retry_until))
                retry_until = GetTickCount64() + RPCN_RETRY_WINDOW_MS;
            if (rpcn_status() != RPCN_RECONNECTING) break;
            ULONGLONG now = GetTickCount64();
            if (now < retry_until) {
                ULONGLONG left = retry_until - now;
                Sleep(left < RPCN_RETRY_INTERVAL_MS ? (DWORD)left : RPCN_RETRY_INTERVAL_MS);
            }
        }
    } else {
        fprintf(stderr, "[RPCN] Could not initialize networking or read RPCN settings.\n");
        AcquireSRWLockExclusive(&session_lock);
        status = RPCN_FAILED;
        ReleaseSRWLockExclusive(&session_lock);
    }
    SecureZeroMemory(&cfg, sizeof(cfg));
    if (winsock) WSACleanup();
    return 0;
}

int rpcn_enabled(void)
{
    return config_get("RPCN", "Host") != NULL;
}

void rpcn_start(void)
{
    AcquireSRWLockExclusive(&session_lock);
    if (status == RPCN_DISABLED || status == RPCN_FAILED) {
        ticket.ready = 0;
        status = RPCN_CONNECTING;
        HANDLE worker = CreateThread(NULL, 0, session_main, NULL, 0, NULL);
        if (worker) CloseHandle(worker);
        else status = RPCN_FAILED;
    }
    ReleaseSRWLockExclusive(&session_lock);
}

enum RpcnStatus rpcn_status(void)
{
    AcquireSRWLockShared(&session_lock);
    enum RpcnStatus result = status;
    ReleaseSRWLockShared(&session_lock);
    return result;
}

int rpcn_profile(RpcnProfile* out)
{
    AcquireSRWLockShared(&session_lock);
    int ready = status == RPCN_ONLINE || status == RPCN_RECONNECTING;
    if (ready) *out = profile;
    ReleaseSRWLockShared(&session_lock);
    return ready;
}

uint64_t rpcn_network_time(void)
{
    AcquireSRWLockShared(&session_lock);
    uint64_t result = (status == RPCN_ONLINE || status == RPCN_RECONNECTING) ?
        time_at_sync + (GetTickCount64() - clock_at_sync) * 1000 : 0;
    ReleaseSRWLockShared(&session_lock);
    return result;
}

int rpcn_request_ticket(const char* service, const void* cookie, size_t size)
{
    size_t length = strlen(service);
    if (!length || length >= sizeof(ticket.service) || size > RPCN_COOKIE_MAX ||
        (size && !cookie)) return 0;

    AcquireSRWLockExclusive(&session_lock);
    int accepted = (status == RPCN_ONLINE || status == RPCN_RECONNECTING) && !ticket.pending && !ticket.ready;
    if (accepted) {
        memcpy(ticket.service, service, length + 1);
        if (size) memcpy(ticket.cookie, cookie, size);
        ticket.cookie_size = size;
        ticket.size = 0;
        ticket.queued = ticket.pending = 1;
        WakeAllConditionVariable(&session_ready);
    }
    ReleaseSRWLockExclusive(&session_lock);
    return accepted;
}

int rpcn_ticket_result(int32_t* result)
{
    AcquireSRWLockExclusive(&session_lock);
    int ready = ticket.ready;
    if (ready) {
        *result = ticket.result;
        ticket.ready = 0;
    }
    ReleaseSRWLockExclusive(&session_lock);
    return ready;
}

uint32_t rpcn_get_ticket(void* data, uint32_t capacity)
{
    AcquireSRWLockShared(&session_lock);
    uint32_t length = ticket.size;
    if (data) {
        if (length > capacity) length = capacity;
        memcpy(data, ticket.data, length);
    }
    ReleaseSRWLockShared(&session_lock);
    return length;
}
