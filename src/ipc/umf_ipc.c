/*
 * umf_ipc.c — §IPC: JSON-RPC 2.0 server over a named pipe
 *
 * The runtime is the server; UMF Studio (or any script) is the client. Each
 * message is one JSON object on a line. Supported methods:
 *     ping, getProcessInfo, getMitigations, listHooks, listMods, evalLua,
 *     traceStart, traceStop, traceStatus, traceJson, traceReset,
 *     subscribe (streams log notifications)
 *
 * A single background thread owns the pipe: it creates one instance, waits
 * for a client, reads newline-delimited requests, dispatches, and writes
 * newline-delimited responses. On disconnect it re-listens, so the client can
 * reconnect freely. All pipe writes are serialized by a lock so log
 * notifications and responses never interleave mid-line.
 */

#include "umf/umf.h"
#include "../core/hooks/umf_veh_watch.h"
#include "../overlay/umf_overlay_model.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#define UMF_IPC_BUF         8192
#define UMF_IPC_LINE_MAX    (1024u * 1024u)   /* full request line, including Lua code */
#define UMF_IPC_MAX_RESP    65536
#define UMF_IPC_MAX_WIRE    (256u * 1024u)    /* full framed response ceiling (covers 128 KiB traceJson) */
#define UMF_IPC_MAX_CLIENTS 4                 /* ADR-058: bounded concurrent clients (Studio + Trainers) */
#define UMF_IPC_PIPE_PREFIX L"\\\\.\\pipe\\umf-studio-"

/* Lock ordering (ADR-058):
 *   1. g_dispatch_lock  (serializes mutating IPC calls & runtimeUnload checks;
 *                        ALWAYS acquired BEFORE umf_lua_exec_lock, never reverse)
 *   2. g_clients_lock   (short lock for g_clients[] & g_overlay_owner_id;
 *                        NEVER held across I/O or Lua execution)
 *   3. client->write_lock (leaf lock around WriteFile on one client pipe) */
typedef struct {
    HANDLE  pipe;
    HANDLE  thread;
    DWORD   thread_id;
    int     client_id;
    bool    active;
    bool    subscribed;
    SRWLOCK write_lock;
} IpcClient;

static IpcClient g_clients[UMF_IPC_MAX_CLIENTS];
static SRWLOCK   g_clients_lock  = SRWLOCK_INIT;
static SRWLOCK   g_dispatch_lock = SRWLOCK_INIT;
static LONG      g_next_client_id = 0;
static int       g_overlay_owner_id = 0;
static __declspec(thread) IpcClient* t_cur_client = NULL;

static HANDLE    g_accept_thread = NULL;
static DWORD     g_accept_tid    = 0;
static volatile LONG g_running   = 0;
static wchar_t   g_pipe_name[128];

static int ipc_active_client_count_locked(void) {
    int n = 0;
    for (int i = 0; i < UMF_IPC_MAX_CLIENTS; ++i)
        if (g_clients[i].active) ++n;
    return n;
}

static int ipc_active_client_count(void) {
    AcquireSRWLockShared(&g_clients_lock);
    int n = ipc_active_client_count_locked();
    ReleaseSRWLockShared(&g_clients_lock);
    return n;
}

/* evalLua runs on its own thread so the pipe thread stays free to answer
 * overlayPoll and other short requests while a long Lua scan runs. One eval at a
 * time: a second request while busy is refused rather than silently queued. */
static volatile LONG g_eval_busy = 0;
static volatile LONG g_draining  = 0;

extern UmfTrampolinePool   g_trampoline_pool;
extern UmfMitigationStatus g_mitigations;

/* ── tiny JSON helpers ── */

/* Find "key" and parse its string value into out. Returns true if found. */
static bool json_get_string(const char* json, const char* key,
                            char* out, size_t outlen) {
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return false;
    p++;

    size_t i = 0;
    while (*p && *p != '"') {
        if (i + 1 >= outlen) {
            out[i] = '\0';
            return false;   /* refuse to silently truncate */
        }
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p++;
            switch (c) {
                case 'n': out[i++] = '\n'; break;
                case 't': out[i++] = '\t'; break;
                case 'r': out[i++] = '\r'; break;
                default:  out[i++] = c;    break;
            }
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return true;
}

/* Extract the raw "id" token (number or string); default "null". */
static void json_get_id(const char* json, char* out, size_t outlen) {
    strncpy(out, "null", outlen - 1);
    out[outlen - 1] = '\0';
    const char* p = strstr(json, "\"id\"");
    if (!p) return;
    p = strchr(p, ':');
    if (!p) return;
    p++;
    while (*p == ' ' || *p == '\t') p++;

    size_t i = 0;
    if (*p == '"') {                       /* string id */
        out[i++] = *p++;
        while (*p && *p != '"' && i + 1 < outlen) out[i++] = *p++;
        if (*p == '"') out[i++] = *p;
    } else {                               /* numeric/null id */
        while (*p && *p != ',' && *p != '}' && i + 1 < outlen) out[i++] = *p++;
    }
    out[i] = '\0';
}

static void json_escape(const char* in, char* out, size_t outlen) {
    size_t j = 0;
    for (const char* p = in; *p && j + 2 < outlen; p++) {
        char c = *p;
        if (c == '"' || c == '\\') { out[j++] = '\\'; out[j++] = c; }
        else if (c == '\n') { out[j++] = '\\'; out[j++] = 'n'; }
        else if (c == '\r') { out[j++] = '\\'; out[j++] = 'r'; }
        else if (c == '\t') { out[j++] = '\\'; out[j++] = 't'; }
        else out[j++] = c;
    }
    out[j] = '\0';
}

/* ── serialized pipe write (per-client leaf lock) ── */
static bool pipe_write_client(IpcClient* cl, const char* s) {
    if (!cl) return false;
    AcquireSRWLockExclusive(&cl->write_lock);
    bool ok = false;
    if (cl->pipe != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        ok = WriteFile(cl->pipe, s, (DWORD)strlen(s), &written, NULL) != 0;
    }
    ReleaseSRWLockExclusive(&cl->write_lock);
    return ok;
}

static bool pipe_write(const char* s) {
    return pipe_write_client(t_cur_client, s);
}

/* ── method dispatch ── */
static void send_error(const char* id, int code, const char* msg);

static void send_result(const char* id, const char* result_json) {
    const size_t idLen = id ? strlen(id) : 4;
    const size_t resLen = result_json ? strlen(result_json) : 4;
    const size_t need = idLen + resLen + 48;
    if (need > UMF_IPC_MAX_WIRE) {
        send_error(id ? id : "null", -32603, "response exceeds IPC wire limit");
        return;
    }
    char* buf = (char*)malloc(need);
    if (!buf) {
        send_error(id ? id : "null", -32603, "oom");
        return;
    }
    int n = snprintf(buf, need,
                     "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}\n",
                     id ? id : "null", result_json ? result_json : "null");
    if (n > 0 && (size_t)n < need) pipe_write(buf);
    free(buf);
}

static void send_error(const char* id, int code, const char* msg) {
    char buf[1024];
    char esc[512];
    json_escape(msg, esc, sizeof(esc));
    snprintf(buf, sizeof(buf),
             "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,"
             "\"message\":\"%s\"}}\n", id, code, esc);
    pipe_write(buf);
}

/* ── evalLua worker ──
 * A long Lua chunk (a whole-process scan) used to run on the pipe thread, so
 * the thread could not read the next request and the client's 5s RPC watchdog
 * fired while the scan was still running. The eval now runs here; the pipe
 * thread keeps serving other methods, and the reply is sent when the chunk
 * finishes. */
typedef struct {
    char       id[64];
    char*      code;
    IpcClient* client;
    int        client_id;
} EvalJob;

static DWORD WINAPI eval_worker(LPVOID param) {
    EvalJob* job = (EvalJob*)param;
    /* Only route replies back if this client slot still belongs to the same client_id. */
    AcquireSRWLockShared(&g_clients_lock);
    bool alive = job->client && job->client->active && job->client->client_id == job->client_id;
    ReleaseSRWLockShared(&g_clients_lock);
    t_cur_client = alive ? job->client : NULL;

    struct lua_State* L = umf_lua_eval_state();
    if (!L) {
        send_error(job->id, -32603, "cannot create sandbox");
    } else {
        umf_lua_exec_lock();
        bool ok = umf_lua_run_string(L, job->code);
        umf_lua_exec_unlock();
        /* Mark idle *before* replying so a client that sees the reply never
         * races a still-busy flag, and the next evalLua is accepted. */
        InterlockedExchange(&g_eval_busy, 0);
        if (ok) {
            send_result(job->id, "{\"ok\":true}");
        } else {
            char esc[1024];
            json_escape(umf_lua_last_error(), esc, sizeof(esc));
            char res[1200];
            snprintf(res, sizeof(res), "{\"ok\":false,\"error\":\"%s\"}", esc);
            send_result(job->id, res);
        }
        free(job->code);
        free(job);
        return 0;
    }
    InterlockedExchange(&g_eval_busy, 0);
    free(job->code);
    free(job);
    return 0;
}

static void handle_request(const char* line) {    char id[64];
    json_get_id(line, id, sizeof(id));

    char method[64];
    if (!json_get_string(line, "method", method, sizeof(method))) {
        send_error(id, -32700, "parse error: no method");
        return;
    }

    if (strcmp(method, "ping") == 0) {
        send_result(id, "{\"pong\":true}");

    } else if (strcmp(method, "getProcessInfo") == 0) {
        char path[MAX_PATH] = "";
        GetModuleFileNameA(NULL, path, MAX_PATH);
        char esc[MAX_PATH * 2];
        json_escape(path, esc, sizeof(esc));
        char res[MAX_PATH * 2 + 64];
        snprintf(res, sizeof(res),
                 "{\"pid\":%lu,\"path\":\"%s\",\"arch\":\"x64\"}",
                 GetCurrentProcessId(), esc);
        send_result(id, res);

    } else if (strcmp(method, "getMitigations") == 0) {
        UmfMitigationStatus m;
        umf_detect_all_mitigations(&m);
        char res[256];
        snprintf(res, sizeof(res),
                 "{\"acg\":%s,\"hvci\":%s,\"cfg\":%s,\"cet_ss\":%s,"
                 "\"cet_ibt\":%s}",
                 m.acg_enforced ? "true" : "false",
                 m.hvci_active ? "true" : "false",
                 m.cfg_enforced ? "true" : "false",
                 m.cet_shadow_stack ? "true" : "false",
                 m.cet_ibt ? "true" : "false");
        send_result(id, res);

    } else if (strcmp(method, "listHooks") == 0) {
        static UmfHookInfo hooks[256];
        int n = umf_hook_list(hooks, 256);
        char* res = (char*)malloc(UMF_IPC_MAX_RESP);
        if (!res) { send_error(id, -32603, "oom"); return; }
        size_t off = 0;
        off += snprintf(res + off, UMF_IPC_MAX_RESP - off, "[");
        for (int i = 0; i < n && off < UMF_IPC_MAX_RESP - 256; i++) {
            char en[UMF_MAX_NAME_LEN * 2];
            json_escape(hooks[i].name, en, sizeof(en));
            off += snprintf(res + off, UMF_IPC_MAX_RESP - off,
                "%s{\"name\":\"%s\",\"address\":\"%p\",\"strategy\":%d,"
                "\"chain\":%d,\"installed\":%s}",
                i ? "," : "", en, hooks[i].address, hooks[i].strategy,
                hooks[i].chain_len, hooks[i].installed ? "true" : "false");
        }
        snprintf(res + off, UMF_IPC_MAX_RESP - off, "]");
        send_result(id, res);
        free(res);

    } else if (strcmp(method, "hookInspect") == 0) {
        /* Snapshot of each active Lua hook's most recent call (Hook Inspector).
         * Values are passed as decimal strings so a 64-bit argument survives JSON
         * without a floating-point round trip. */
        /* Ids are allocated slots and can become sparse after a hot-reload
         * releases a hook, so scan the whole table; inspect() skips inactive
         * slots. */
        char* res = (char*)malloc(UMF_IPC_MAX_RESP);
        if (!res) { send_error(id, -32603, "oom"); return; }
        size_t off = 0;
        off += snprintf(res + off, UMF_IPC_MAX_RESP - off, "[");
        bool first = true;
        for (int i = 0; i < UMF_MAX_LUA_HOOKS && off < UMF_IPC_MAX_RESP - 512; i++) {
            UmfLuaHookHit hit;
            if (!umf_lua_hook_inspect(i, &hit)) continue;
            off += snprintf(res + off, UMF_IPC_MAX_RESP - off,
                "%s{\"id\":%d,\"target\":\"%llX\",\"hits\":%lld,\"tick\":%lld,"
                "\"args\":[\"%llX\",\"%llX\",\"%llX\",\"%llX\"],"
                "\"xmm\":[\"%llX\",\"%llX\",\"%llX\",\"%llX\"],\"result\":\"%llX\"}",
                first ? "" : ",", hit.id, (unsigned long long)hit.target,
                hit.hitCount, hit.lastTickMsc,
                (unsigned long long)hit.lastArgs[0], (unsigned long long)hit.lastArgs[1],
                (unsigned long long)hit.lastArgs[2], (unsigned long long)hit.lastArgs[3],
                (unsigned long long)hit.lastXmm[0], (unsigned long long)hit.lastXmm[1],
                (unsigned long long)hit.lastXmm[2], (unsigned long long)hit.lastXmm[3],
                (unsigned long long)hit.lastResult);
            first = false;
        }
        snprintf(res + off, UMF_IPC_MAX_RESP - off, "]");
        send_result(id, res);
        free(res);

    } else if (strcmp(method, "listMods") == 0) {
        static UmfModInfo mods[128];
        int n = umf_mod_list(mods, 128);
        char* res = (char*)malloc(UMF_IPC_MAX_RESP);
        if (!res) { send_error(id, -32603, "oom"); return; }
        size_t off = 0;
        off += snprintf(res + off, UMF_IPC_MAX_RESP - off, "[");
        for (int i = 0; i < n && off < UMF_IPC_MAX_RESP - 256; i++) {
            char en[256], ev[80];
            json_escape(mods[i].name, en, sizeof(en));
            json_escape(mods[i].version, ev, sizeof(ev));
            off += snprintf(res + off, UMF_IPC_MAX_RESP - off,
                "%s{\"name\":\"%s\",\"version\":\"%s\",\"type\":%d,"
                "\"caps\":%u,\"priority\":%d,\"active\":%s,"
                "\"category\":\"%s\",\"audience\":\"%s\"}",
                i ? "," : "", en, ev, mods[i].type, mods[i].capabilities,
                mods[i].priority, mods[i].active ? "true" : "false",
                umf_mod_category_name((UmfModCategory)mods[i].category),
                umf_mod_audience_name((UmfModAudience)mods[i].audience));
        }
        snprintf(res + off, UMF_IPC_MAX_RESP - off, "]");
        send_result(id, res);
        free(res);

    } else if (strcmp(method, "evalLua") == 0) {
        size_t codecap = strlen(line) + 1;
        char* code = (char*)malloc(codecap);
        if (!code) {
            send_error(id, -32603, "out of memory");
            return;
        }
        if (!json_get_string(line, "code", code, codecap)) {
            free(code);
            send_error(id, -32602, "missing or oversized 'code'");
            return;
        }
        if (InterlockedCompareExchange(&g_draining, 0, 0) != 0) {
            free(code);
            send_error(id, -32000, "runtime is deactivating");
            return;
        }
        if (InterlockedCompareExchange(&g_eval_busy, 1, 0) != 0) {
            free(code);
            send_error(id, -32000, "a Lua eval is already running");
            return;
        }
        EvalJob* job = (EvalJob*)calloc(1, sizeof(*job));
        if (!job) {
            free(code);
            InterlockedExchange(&g_eval_busy, 0);
            send_error(id, -32603, "out of memory");
            return;
        }
        strncpy(job->id, id, sizeof(job->id) - 1);
        job->id[sizeof(job->id) - 1] = '\0';
        job->code = code;
        job->client = t_cur_client;
        job->client_id = t_cur_client ? t_cur_client->client_id : 0;
        HANDLE th = CreateThread(NULL, 0, eval_worker, job, 0, NULL);
        if (!th) {
            InterlockedExchange(&g_eval_busy, 0);
            free(job->code);
            free(job);
            send_error(id, -32603, "cannot start the Lua worker");
            return;
        }
        CloseHandle(th);   /* detached: the worker owns job memory */

    } else if (strcmp(method, "overlayBegin") == 0) {
        AcquireSRWLockExclusive(&g_clients_lock);
        if (t_cur_client) g_overlay_owner_id = t_cur_client->client_id;
        ReleaseSRWLockExclusive(&g_clients_lock);
        umf_overlay_model_begin_batch();
        send_result(id, "{\"ok\":true}");

    } else if (strcmp(method, "overlayRow") == 0) {
        char label[UMF_OVERLAY_LABEL];
        if (!json_get_string(line, "label", label, sizeof(label))) {
            send_error(id, -32602, "missing 'label'");
            return;
        }
        char hot[32];
        int hotkey = 0;
        if (json_get_string(line, "hotkey", hot, sizeof(hot))) hotkey = atoi(hot);
        char ons[16];
        int on = 0;
        if (json_get_string(line, "on", ons, sizeof(ons))) on = atoi(ons);
        char pname[UMF_OVERLAY_PARAM_NAME] = {0}, pmins[32] = {0}, pmaxs[32] = {0}, psteps[32] = {0};
        json_get_string(line, "paramName", pname, sizeof(pname));
        double pmin = 0.1, pmax = 100.0, pstep = 0.5;
        if (json_get_string(line, "paramMin", pmins, sizeof(pmins)))   pmin  = strtod(pmins, NULL);
        if (json_get_string(line, "paramMax", pmaxs, sizeof(pmaxs)))   pmax  = strtod(pmaxs, NULL);
        if (json_get_string(line, "paramStep", psteps, sizeof(psteps))) pstep = strtod(psteps, NULL);
        bool added = pname[0]
            ? umf_overlay_model_stage_row_ex(label, hotkey, on, pname, pmin, pmax, pstep)
            : umf_overlay_model_stage_row(label, hotkey, on);
        send_result(id, added ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"row cap\"}");

    } else if (strcmp(method, "overlayArm") == 0) {
        bool ok = umf_overlay_dx11_auto_init();
        send_result(id, ok ? "{\"armed\":true}" : "{\"armed\":false}");

    } else if (strcmp(method, "overlayEnd") == 0) {
        umf_overlay_model_commit_batch();
        send_result(id, "{\"enabled\":true}");

    } else if (strcmp(method, "overlayDisable") == 0) {
        bool mayDisable = true;
        AcquireSRWLockExclusive(&g_clients_lock);
        int cid = t_cur_client ? t_cur_client->client_id : 0;
        if (g_overlay_owner_id != 0 && cid != 0 && g_overlay_owner_id != cid) {
            mayDisable = false;
        } else {
            g_overlay_owner_id = 0;
        }
        ReleaseSRWLockExclusive(&g_clients_lock);
        if (mayDisable) {
            umf_overlay_model_set_enabled(false);
            umf_overlay_model_clear();
        }
        send_result(id, mayDisable ? "{\"enabled\":false,\"handoffPreserved\":false}"
                                   : "{\"enabled\":true,\"handoffPreserved\":true}");

    } else if (strcmp(method, "overlayToggle") == 0) {
        bool next = !umf_overlay_is_hidden();
        umf_overlay_set_hidden(next);
        send_result(id, next ? "{\"hidden\":true}" : "{\"hidden\":false}");

    } else if (strcmp(method, "overlayToast") == 0) {
        char text[UMF_OVERLAY_TOAST_TEXT] = {0}, ks[16] = {0};
        if (!json_get_string(line, "text", text, sizeof(text)) || !text[0]) {
            send_error(id, -32602, "missing 'text'");
        } else {
            int kind = json_get_string(line, "kind", ks, sizeof(ks)) ? atoi(ks) : 0;
            umf_overlay_toast_push(text, kind, 1800, GetTickCount64());
            send_result(id, "{\"ok\":true}");
        }

    } else if (strcmp(method, "setParam") == 0) {
        char pname[32] = {0}, pval[64] = {0};
        if (!json_get_string(line, "name", pname, sizeof(pname)) || !pname[0]) {
            send_error(id, -32602, "missing 'name'");
        } else {
            double v = 0.0;
            if (json_get_string(line, "value", pval, sizeof(pval))) v = strtod(pval, NULL);
            bool ok = umf_param_set(pname, v);
            send_result(id, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"param table full\"}");
        }

    } else if (strcmp(method, "getParam") == 0) {
        char pname[32] = {0};
        if (!json_get_string(line, "name", pname, sizeof(pname)) || !pname[0]) {
            send_error(id, -32602, "missing 'name'");
        } else {
            bool found = false;
            double v = umf_param_get(pname, 0.0, &found);
            char res[128];
            snprintf(res, sizeof(res), "{\"found\":%s,\"value\":%.6g}", found ? "true" : "false", v);
            send_result(id, res);
        }

    } else if (strcmp(method, "getCapturedPtr") == 0) {
        char pname[32] = {0};
        if (!json_get_string(line, "name", pname, sizeof(pname)) || !pname[0]) {
            send_error(id, -32602, "missing 'name'");
        } else {
            bool found = false;
            uint64_t addr = umf_capture_ptr_get(pname, &found);
            char res[128];
            snprintf(res, sizeof(res), "{\"found\":%s,\"addr\":\"0x%llX\"}",
                     found ? "true" : "false", (unsigned long long)addr);
            send_result(id, res);
        }

    } else if (strcmp(method, "overlayPoll") == 0) {
        int idx = umf_overlay_model_poll_toggled();
        int on = 0;
        UmfOverlayRow row;
        if (idx >= 0 && umf_overlay_model_get(idx, &row)) on = row.on;
        char res[96];
        snprintf(res, sizeof(res), "{\"index\":%d,\"on\":%d}", idx, on);
        send_result(id, res);

    } else if (strcmp(method, "overlaySetOn") == 0) {
        char is[16], ons[16];
        int index = -1, on = 0;
        if (json_get_string(line, "index", is, sizeof(is))) index = atoi(is);
        if (json_get_string(line, "on", ons, sizeof(ons))) on = atoi(ons);
        umf_overlay_model_set_on(index, on);
        send_result(id, "{\"ok\":true}");

    } else if (strcmp(method, "traceStart") == 0) {
        char addrs[64];
        char maxs[32];
        char caps[32];
        if (!json_get_string(line, "address", addrs, sizeof(addrs))) {
            send_error(id, -32602, "missing 'address'");
            return;
        }
        unsigned long long addr = strtoull(addrs, NULL, 16);
        unsigned long max_calls = 0;
        if (json_get_string(line, "maxCalls", maxs, sizeof(maxs))) max_calls = (unsigned)strtoul(maxs, NULL, 10);
        if (json_get_string(line, "ringCap", caps, sizeof(caps))) {
            unsigned long ring_cap = strtoul(caps, NULL, 10);
            if (ring_cap >= UMF_TRACE_RING_MIN && ring_cap <= UMF_TRACE_RING_MAX)
                umf_trace_set_capacity((uint32_t)ring_cap);
        }
        bool ok = umf_trace_start((uintptr_t)addr, max_calls);
        char res[160];
        snprintf(res, sizeof(res), "{\"ok\":%s,\"address\":\"0x%llX\",\"capacity\":%llu}",
                 ok ? "true" : "false", addr, (unsigned long long)umf_trace_capacity());
        send_result(id, res);

    } else if (strcmp(method, "traceStop") == 0) {
        bool restored = umf_trace_stop();
        char res[160];
        snprintf(res, sizeof(res), "{\"ok\":true,\"restored\":%s,\"count\":%llu,\"recorded\":%u}",
                 restored ? "true" : "false", (unsigned long long)umf_trace_count(),
                 umf_trace_valid_count());
        send_result(id, res);

    } else if (strcmp(method, "traceStatus") == 0) {
        char res[192];
        snprintf(res, sizeof(res), "{\"active\":%s,\"count\":%llu,\"recorded\":%u,\"capacity\":%llu,\"dropped\":%llu}",
                 umf_trace_active() ? "true" : "false", (unsigned long long)umf_trace_count(),
                 umf_trace_valid_count(), (unsigned long long)umf_trace_capacity(),
                 (unsigned long long)umf_trace_dropped());
        send_result(id, res);

    } else if (strcmp(method, "traceJson") == 0) {
        char* buf = (char*)malloc(128 * 1024);
        if (!buf) { send_error(id, -32603, "oom"); return; }
        if (!umf_trace_write_json(buf, 128 * 1024)) { free(buf); send_error(id, -32603, "trace json overflow"); return; }
        send_result(id, buf);
        free(buf);

    } else if (strcmp(method, "traceReset") == 0) {
        bool wasActive = umf_trace_active();
        if (wasActive) umf_trace_stop();
        umf_trace_reset();
        send_result(id, "{\"ok\":true}");

    } else if (strcmp(method, "caps") == 0) {
        char res[256];
        snprintf(res, sizeof(res),
                 "{\"version\":\"%s\",\"unload\":true,\"vehWatch\":true,\"vehRegistered\":%s,"
                 "\"clients\":%d,\"maxClients\":%d}",
                 UMF_VERSION_STRING,
                 umf_runtime_veh_ever_registered() ? "true" : "false",
                 ipc_active_client_count(), UMF_IPC_MAX_CLIENTS);
        send_result(id, res);

    } else if (strcmp(method, "vehWatchStart") == 0) {
        if (InterlockedCompareExchange(&g_draining, 0, 0) != 0) {
            send_error(id, -32000, "runtime is deactivating");
            return;
        }
        char addr_s[64] = {0}, size_s[16] = {0}, onw_s[16] = {0};
        json_get_string(line, "address", addr_s, sizeof(addr_s));
        json_get_string(line, "size", size_s, sizeof(size_s));
        json_get_string(line, "onWrite", onw_s, sizeof(onw_s));
        unsigned long long addr = strtoull(addr_s, NULL, 0);
        size_t sz = size_s[0] ? (size_t)strtoull(size_s, NULL, 10) : 4;
        bool on_write = !(strcmp(onw_s, "0") == 0 || strcmp(onw_s, "false") == 0);
        char verr[192] = {0};
        if (!umf_veh_watch_start((uintptr_t)addr, sz, on_write, verr, sizeof(verr))) {
            send_error(id, -32000, verr[0] ? verr : "vehWatchStart failed");
            return;
        }
        send_result(id, "{\"ok\":true,\"mode\":\"veh_dr0\"}");

    } else if (strcmp(method, "vehWatchStop") == 0) {
        bool verified = false;
        umf_veh_watch_stop(&verified);
        size_t total = 0;
        uint64_t dropped = 0;
        umf_veh_watch_poll(0, NULL, 0, &total, &dropped);
        char res[192];
        snprintf(res, sizeof(res),
                 "{\"ok\":true,\"verified\":%s,\"total\":%zu,\"dropped\":%llu}",
                 verified ? "true" : "false", total, (unsigned long long)dropped);
        send_result(id, res);

    } else if (strcmp(method, "vehWatchPoll") == 0) {
        char cur_s[32] = {0};
        json_get_string(line, "cursor", cur_s, sizeof(cur_s));
        size_t cursor = cur_s[0] ? (size_t)strtoull(cur_s, NULL, 10) : 0;
        UmfVehHit batch[32];
        size_t total = 0;
        uint64_t dropped = 0;
        size_t n = umf_veh_watch_poll(cursor, batch, 32, &total, &dropped);
        char* out = (char*)malloc(48 * 1024);
        if (!out) { send_error(id, -32603, "oom"); return; }
        size_t pos = 0;
        pos += (size_t)snprintf(out + pos, 48 * 1024 - pos,
                                "{\"active\":%s,\"total\":%zu,\"dropped\":%llu,\"nextCursor\":%zu,\"hits\":[",
                                umf_veh_watch_active() ? "true" : "false",
                                total, (unsigned long long)dropped, cursor + n);
        for (size_t i = 0; i < n && pos + 512 < 48 * 1024; ++i) {
            const UmfVehHit* h = &batch[i];
            pos += (size_t)snprintf(out + pos, 48 * 1024 - pos,
                "%s{\"rip\":\"%llX\",\"tid\":%u,\"count\":%u,"
                "\"rcx\":\"%llX\",\"rdx\":\"%llX\",\"r8\":\"%llX\",\"r9\":\"%llX\",\"rsp\":\"%llX\","
                "\"xmm0\":\"%llX\",\"xmm1\":\"%llX\",\"xmm2\":\"%llX\",\"xmm3\":\"%llX\","
                "\"stack\":[\"%llX\",\"%llX\",\"%llX\",\"%llX\"],\"stackCount\":%u}",
                i ? "," : "",
                (unsigned long long)h->rip, h->tid, h->count,
                (unsigned long long)h->rcx, (unsigned long long)h->rdx,
                (unsigned long long)h->r8, (unsigned long long)h->r9, (unsigned long long)h->rsp,
                (unsigned long long)h->xmm0, (unsigned long long)h->xmm1,
                (unsigned long long)h->xmm2, (unsigned long long)h->xmm3,
                (unsigned long long)h->stack[0], (unsigned long long)h->stack[1],
                (unsigned long long)h->stack[2], (unsigned long long)h->stack[3],
                h->stack_count);
        }
        snprintf(out + pos, 48 * 1024 - pos, "]}");
        send_result(id, out);
        free(out);

    } else if (strcmp(method, "runtimeUnload") == 0) {
        /* ADR-058: check active_clients > 1 atomically under g_dispatch_lock so a
         * concurrent client connect cannot race with unload. */
        AcquireSRWLockExclusive(&g_dispatch_lock);
        int nclients = ipc_active_client_count();
        if (nclients > 1) {
            ReleaseSRWLockExclusive(&g_dispatch_lock);
            char msg[192];
            snprintf(msg, sizeof(msg),
                     "another client is still connected to the runtime pipe (%d clients active) - close it before unloading",
                     nclients);
            send_error(id, -32000, msg);
            return;
        }
        if (InterlockedCompareExchange(&g_eval_busy, 0, 0) != 0) {
            ReleaseSRWLockExclusive(&g_dispatch_lock);
            send_error(id, -32000, "a Lua eval is still running - wait for it to finish before unloading");
            return;
        }
        char armed_reason[256] = {0};
        int armed = umf_runtime_armed_summary(armed_reason, sizeof(armed_reason));
        if (armed > 0) {
            ReleaseSRWLockExclusive(&g_dispatch_lock);
            char msg[320];
            snprintf(msg, sizeof(msg),
                     "%d hook(s)/patch(es) still armed (%s) - disable them before unloading the runtime",
                     armed, armed_reason);
            send_error(id, -32000, msg);
            return;
        }
        bool veh_used = umf_runtime_veh_ever_registered();
        bool stage_b = !veh_used;
        const char* reason = veh_used ? "in-process VEH watch was registered - restart game to unload DLL" : "ok";
        InterlockedExchange(&g_draining, 1);
        ReleaseSRWLockExclusive(&g_dispatch_lock);
        char res[256];
        snprintf(res, sizeof(res),
                 "{\"ok\":true,\"phase\":\"deactivating\",\"stageBEligible\":%s,\"reason\":\"%s\"}",
                 stage_b ? "true" : "false", reason);
        send_result(id, res);
        if (t_cur_client && t_cur_client->pipe != INVALID_HANDLE_VALUE)
            FlushFileBuffers(t_cur_client->pipe);
        umf_runtime_begin_deactivate_and_unload(stage_b);

    } else if (strcmp(method, "subscribe") == 0) {
        AcquireSRWLockExclusive(&g_clients_lock);
        if (t_cur_client) t_cur_client->subscribed = true;
        ReleaseSRWLockExclusive(&g_clients_lock);
        send_result(id, "{\"subscribed\":true}");

    } else {
        send_error(id, -32601, "method not found");
    }
}

/* ── per-client reader thread (ADR-058) ── */
static DWORD WINAPI ipc_client_thread(LPVOID param) {
    IpcClient* cl = (IpcClient*)param;
    t_cur_client = cl;

    char* line = (char*)malloc(UMF_IPC_LINE_MAX);
    size_t used = 0;
    bool overflow = false;

    while (line && InterlockedCompareExchange(&g_running, 1, 1) == 1) {
        DWORD avail = 0;
        if (!PeekNamedPipe(cl->pipe, NULL, 0, NULL, &avail, NULL))
            break;                      /* client disconnected */
        if (avail == 0) { Sleep(2); continue; }

        char chunk[1024];
        DWORD toread = avail < sizeof(chunk) ? avail : (DWORD)sizeof(chunk);
        DWORD got = 0;
        if (!ReadFile(cl->pipe, chunk, toread, &got, NULL) || got == 0)
            break;

        for (DWORD k = 0; k < got; k++) {
            char c = chunk[k];
            if (c == '\n') {
                line[used] = '\0';
                if (overflow) {
                    char idbuf[64] = "null";
                    json_get_string(line, "id", idbuf, sizeof(idbuf));
                    send_error(idbuf, -32600, "request line exceeds the IPC limit");
                    overflow = false;
                } else if (used > 0) {
                    handle_request(line);
                }
                used = 0;
            } else if (used + 1 < UMF_IPC_LINE_MAX) {
                line[used++] = c;
            } else {
                overflow = true;
            }
        }
    }
    free(line);

    AcquireSRWLockExclusive(&cl->write_lock);
    if (cl->pipe != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(cl->pipe);
        DisconnectNamedPipe(cl->pipe);
        CloseHandle(cl->pipe);
        cl->pipe = INVALID_HANDLE_VALUE;
    }
    ReleaseSRWLockExclusive(&cl->write_lock);

    AcquireSRWLockExclusive(&g_clients_lock);
    if (g_overlay_owner_id == cl->client_id) g_overlay_owner_id = 0;
    cl->subscribed = false;
    cl->active = false;
    cl->client_id = 0;
    cl->thread_id = 0;
    ReleaseSRWLockExclusive(&g_clients_lock);
    t_cur_client = NULL;
    return 0;
}

/* ── pipe acceptor thread (bounded UMF_IPC_MAX_CLIENTS = 4) ── */
static DWORD WINAPI ipc_accept_thread(LPVOID param) {
    (void)param;

    while (InterlockedCompareExchange(&g_running, 1, 1) == 1) {
        /* If all 4 slots are full, wait briefly before creating another instance
         * so a 5th client receives ERROR_PIPE_BUSY cleanly. */
        if (ipc_active_client_count() >= UMF_IPC_MAX_CLIENTS) {
            Sleep(15);
            continue;
        }
        HANDLE pipe = CreateNamedPipeW(
            g_pipe_name,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            UMF_IPC_MAX_CLIENTS, UMF_IPC_BUF, UMF_IPC_BUF, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(15);
            continue;
        }

        BOOL connected = ConnectNamedPipe(pipe, NULL)
                       || GetLastError() == ERROR_PIPE_CONNECTED;
        if (!connected || InterlockedCompareExchange(&g_running, 1, 1) != 1) {
            CloseHandle(pipe);
            break;
        }

        IpcClient* slot = NULL;
        AcquireSRWLockExclusive(&g_clients_lock);
        for (int i = 0; i < UMF_IPC_MAX_CLIENTS; ++i) {
            if (!g_clients[i].active) {
                if (g_clients[i].thread) {
                    CloseHandle(g_clients[i].thread);
                    g_clients[i].thread = NULL;
                }
                g_clients[i].pipe = pipe;
                g_clients[i].active = true;
                g_clients[i].subscribed = false;
                g_clients[i].client_id = (int)InterlockedIncrement(&g_next_client_id);
                InitializeSRWLock(&g_clients[i].write_lock);
                slot = &g_clients[i];
                break;
            }
        }
        ReleaseSRWLockExclusive(&g_clients_lock);

        if (!slot) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        HANDLE th = CreateThread(NULL, 0, ipc_client_thread, slot, 0, &slot->thread_id);
        if (!th) {
            AcquireSRWLockExclusive(&g_clients_lock);
            slot->active = false;
            slot->pipe = INVALID_HANDLE_VALUE;
            ReleaseSRWLockExclusive(&g_clients_lock);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        AcquireSRWLockExclusive(&g_clients_lock);
        slot->thread = th;
        ReleaseSRWLockExclusive(&g_clients_lock);
    }
    return 0;
}

/* ── public API ── */

bool umf_ipc_start(void) {
    if (InterlockedCompareExchange(&g_running, 1, 0) != 0) return true; /* already */
    InterlockedExchange(&g_draining, 0);
    AcquireSRWLockExclusive(&g_clients_lock);
    memset(g_clients, 0, sizeof(g_clients));
    for (int i = 0; i < UMF_IPC_MAX_CLIENTS; ++i) g_clients[i].pipe = INVALID_HANDLE_VALUE;
    g_overlay_owner_id = 0;
    ReleaseSRWLockExclusive(&g_clients_lock);

    swprintf(g_pipe_name, 128, L"%s%lu", UMF_IPC_PIPE_PREFIX, GetCurrentProcessId());

    g_accept_thread = CreateThread(NULL, 0, ipc_accept_thread, NULL, 0, &g_accept_tid);
    if (!g_accept_thread) {
        InterlockedExchange(&g_running, 0);
        UMF_ERROR("IPC: CreateThread failed: %lu", GetLastError());
        return false;
    }

    UMF_INFO("IPC server listening on %ls (max %d clients)", g_pipe_name, UMF_IPC_MAX_CLIENTS);
    return true;
}

void umf_ipc_stop(void) {
    if (InterlockedCompareExchange(&g_running, 0, 1) != 1) return;

    /* Unblock ConnectNamedPipe (if waiting) with a throwaway client. */
    HANDLE h = CreateFileW(g_pipe_name, GENERIC_READ | GENERIC_WRITE,
                           0, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (g_accept_tid) CancelSynchronousIo(g_accept_thread);

    if (g_accept_thread) {
        WaitForSingleObject(g_accept_thread, 5000);
        CloseHandle(g_accept_thread);
        g_accept_thread = NULL;
    }
    g_accept_tid = 0;

    HANDLE joinHandles[UMF_IPC_MAX_CLIENTS];
    int joinCount = 0;
    AcquireSRWLockExclusive(&g_clients_lock);
    for (int i = 0; i < UMF_IPC_MAX_CLIENTS; ++i) {
        if (g_clients[i].thread) {
            CancelSynchronousIo(g_clients[i].thread);
            joinHandles[joinCount++] = g_clients[i].thread;
            g_clients[i].thread = NULL;
        }
    }
    ReleaseSRWLockExclusive(&g_clients_lock);

    for (int i = 0; i < joinCount; ++i) {
        WaitForSingleObject(joinHandles[i], 3000);
        CloseHandle(joinHandles[i]);
    }
    UMF_INFO("IPC server stopped");
}

bool umf_ipc_is_running(void) {
    return InterlockedCompareExchange(&g_running, 1, 1) == 1;
}

const char* umf_ipc_pipe_name(void) {
    static char name[160];
    WideCharToMultiByte(CP_UTF8, 0, g_pipe_name, -1, name, sizeof(name), NULL, NULL);
    return name;
}

/* Called from the logging path to stream a log line to all subscribed clients. */
void umf_ipc_on_log(int level, const char* msg) {
    if (!umf_ipc_is_running()) return;
    if (InterlockedCompareExchange(&g_running, 1, 1) != 1) return;

    char esc[2048];
    json_escape(msg, esc, sizeof(esc));
    char line[2200];
    snprintf(line, sizeof(line),
             "{\"jsonrpc\":\"2.0\",\"method\":\"log\",\"params\":"
             "{\"level\":%d,\"msg\":\"%s\"}}\n", level, esc);

    for (int i = 0; i < UMF_IPC_MAX_CLIENTS; ++i) {
        AcquireSRWLockShared(&g_clients_lock);
        bool send = g_clients[i].active && g_clients[i].subscribed;
        ReleaseSRWLockShared(&g_clients_lock);
        if (send) pipe_write_client(&g_clients[i], line);
    }
}
