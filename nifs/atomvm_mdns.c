/*
 * This file is part of atomvm_mdns.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0 OR LGPL-2.1-or-later
 */

/*
 * mDNS / DNS-SD for AtomVM on ESP32: NIFs of the `mdns` Erlang module, on top of the espressif/mdns
 * component.
 *
 * The responder (host name, services) runs in the mDNS task of espressif/mdns, which follows the
 * Wi-Fi station by itself: after a reconnection it announces the host and its services again.
 * query_host/1,2 and browse/3 run on the calling scheduler and block it until they complete.
 */

#include <sdkconfig.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <esp_err.h>
#include <esp_log.h>
#include <esp_netif_ip_addr.h>
#include <mdns.h>

#include <context.h>
#include <defaultatoms.h>
#include <globalcontext.h>
#include <interop.h>
#include <memory.h>
#include <nifs.h>
#include <term.h>

#include "esp32_sys.h"

#define TAG "atomvm_mdns"

// mdns_query_ptr: maximum number of answers returned by browse/3
#define BROWSE_MAX_RESULTS 32
// upper bound of the timeouts of query_host/2 and browse/3 (they block a scheduler)
#define MAX_TIMEOUT_MS 30000
#define DEFAULT_QUERY_TIMEOUT_MS 2000
#define LOCAL_SUFFIX ".local"

// ---------------------------------------------------------------------------------------------
// Terms

static term make_atom(GlobalContext *glb, const char *name)
{
    // AtomString: length byte followed by the characters
    char buf[32];
    size_t len = strlen(name);
    if (len > sizeof(buf) - 1) {
        len = sizeof(buf) - 1;
    }
    buf[0] = (char) len;
    memcpy(buf + 1, name, len);
    // copy: the atom table keeps the pointer of a new atom, and buf is on the stack
    int index = globalcontext_insert_atom_maybe_copy(glb, (AtomString) buf, 1);
    return term_from_atom_index(index);
}

static const char *esp_err_reason(esp_err_t err)
{
    switch (err) {
        case ESP_ERR_INVALID_STATE:
            return "not_started";
        case ESP_ERR_NO_MEM:
            return "enomem";
        case ESP_ERR_INVALID_ARG:
            return "einval";
        case ESP_ERR_NOT_FOUND:
            return "not_found";
        case ESP_ERR_TIMEOUT:
            return "timeout";
        default:
            return "failed";
    }
}

static term error_tuple(Context *ctx, const char *reason)
{
    if (UNLIKELY(memory_ensure_free(ctx, TUPLE_SIZE(2)) != MEMORY_GC_OK)) {
        RAISE_ERROR(OUT_OF_MEMORY_ATOM);
    }
    term t = term_alloc_tuple(2, &ctx->heap);
    term_put_tuple_element(t, 0, ERROR_ATOM);
    term_put_tuple_element(t, 1, make_atom(ctx->global, reason));
    return t;
}

static term ok_or_error(Context *ctx, esp_err_t err)
{
    if (err != ESP_OK) {
        return error_tuple(ctx, esp_err_reason(err));
    }
    return OK_ATOM;
}

// String argument (binary or charlist) → malloc'ed C string, or NULL (badarg).
static char *string_arg(term t)
{
    int ok;
    char *s = interop_term_to_string(t, &ok);
    if (!ok) {
        free(s);
        return NULL;
    }
    return s;
}

static bool timeout_arg(term t, uint32_t *timeout)
{
    if (!term_is_integer(t)) {
        return false;
    }
    avm_int_t v = term_to_int(t);
    if (v < 0 || v > MAX_TIMEOUT_MS) {
        return false;
    }
    *timeout = (uint32_t) v;
    return true;
}

// "name.local" → "name" (in place): the mdns functions want the bare host name.
static void strip_local_suffix(char *name)
{
    size_t len = strlen(name);
    size_t slen = strlen(LOCAL_SUFFIX);
    if (len > slen && strcasecmp(name + len - slen, LOCAL_SUFFIX) == 0) {
        name[len - slen] = '\0';
    }
}

// ---------------------------------------------------------------------------------------------
// Responder

// mdns:start(Hostname) / mdns:start(Hostname, InstanceName) -> ok | {error, Reason}
//
// Starts the responder (if it is not running yet), then sets the host name (Hostname.local) and the
// default instance name of the services (Hostname for start/1).
static term nif_start(Context *ctx, int argc, term argv[])
{
    char *hostname = string_arg(argv[0]);
    char *instance = string_arg(argc > 1 ? argv[1] : argv[0]);
    if (IS_NULL_PTR(hostname) || IS_NULL_PTR(instance) || hostname[0] == '\0') {
        free(hostname);
        free(instance);
        RAISE_ERROR(BADARG_ATOM);
    }
    strip_local_suffix(hostname);

    esp_err_t err = mdns_init(); // ESP_OK if already running
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init failed (%s)", esp_err_to_name(err));
    }
    if (err == ESP_OK) {
        err = mdns_hostname_set(hostname);
    }
    if (err == ESP_OK) {
        err = mdns_instance_name_set(instance);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "responder started: %s.local", hostname);
    }
    free(hostname);
    free(instance);
    return ok_or_error(ctx, err);
}

// mdns:stop() -> ok   (removes every service and stops the responder)
static term nif_stop(Context *ctx, int argc, term argv[])
{
    UNUSED(ctx);
    UNUSED(argc);
    UNUSED(argv);
    mdns_free();
    return OK_ATOM;
}

// mdns:add_service(Instance, Type, Proto, Port, TxtMap) -> ok | {error, Reason}
//
// Instance may be `undefined` (default instance name set by start). TxtMap: #{Key => Value}, binaries
// or strings.
static term nif_add_service(Context *ctx, int argc, term argv[])
{
    UNUSED(argc);
    term txt_map = argv[4];
    if (!term_is_integer(argv[3]) || !term_is_map(txt_map)) {
        RAISE_ERROR(BADARG_ATOM);
    }
    avm_int_t port = term_to_int(argv[3]);
    if (port < 0 || port > 0xFFFF) {
        RAISE_ERROR(BADARG_ATOM);
    }

    char *instance = NULL;
    bool ok = true;
    if (argv[0] != UNDEFINED_ATOM) {
        instance = string_arg(argv[0]);
        ok = !IS_NULL_PTR(instance);
    }
    char *type = string_arg(argv[1]);
    char *proto = string_arg(argv[2]);
    size_t count = (size_t) term_get_map_size(txt_map);
    mdns_txt_item_t *txt = calloc(count > 0 ? count : 1, sizeof(mdns_txt_item_t));
    ok = ok && !IS_NULL_PTR(type) && !IS_NULL_PTR(proto) && !IS_NULL_PTR(txt);
    size_t filled = 0;
    for (size_t i = 0; ok && i < count; i++) {
        char *key = string_arg(term_get_map_key(txt_map, i));
        char *value = string_arg(term_get_map_value(txt_map, i));
        if (IS_NULL_PTR(key) || IS_NULL_PTR(value)) {
            free(key);
            free(value);
            ok = false;
            break;
        }
        txt[i].key = key;
        txt[i].value = value;
        filled++;
    }

    esp_err_t err = ESP_OK;
    if (ok) {
        // mdns copies the strings
        err = mdns_service_add(instance, type, proto, (uint16_t) port, txt, count);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mdns_service_add %s.%s failed (%s)", type, proto, esp_err_to_name(err));
        }
    }

    for (size_t i = 0; i < filled; i++) {
        free((char *) txt[i].key);
        free((char *) txt[i].value);
    }
    free(txt);
    free(instance);
    free(type);
    free(proto);
    if (!ok) {
        RAISE_ERROR(BADARG_ATOM);
    }
    return ok_or_error(ctx, err);
}

// mdns:remove_service(Type, Proto) -> ok | {error, Reason}
static term nif_remove_service(Context *ctx, int argc, term argv[])
{
    UNUSED(argc);
    char *type = string_arg(argv[0]);
    char *proto = string_arg(argv[1]);
    if (IS_NULL_PTR(type) || IS_NULL_PTR(proto)) {
        free(type);
        free(proto);
        RAISE_ERROR(BADARG_ATOM);
    }
    esp_err_t err = mdns_service_remove(type, proto);
    free(type);
    free(proto);
    return ok_or_error(ctx, err);
}

// ---------------------------------------------------------------------------------------------
// Queries

// esp_ip4_addr_t holds the address in network byte order: first octet in the lowest byte
static term make_ip4_tuple(uint32_t addr, Heap *heap)
{
    term t = term_alloc_tuple(4, heap);
    for (int i = 0; i < 4; i++) {
        term_put_tuple_element(t, i, term_from_int((addr >> (8 * i)) & 0xFF));
    }
    return t;
}

// mdns:query_host(Name) / mdns:query_host(Name, TimeoutMs) -> {ok, {A, B, C, D}} | {error, Reason}
static term nif_query_host(Context *ctx, int argc, term argv[])
{
    uint32_t timeout = DEFAULT_QUERY_TIMEOUT_MS;
    if (argc > 1 && !timeout_arg(argv[1], &timeout)) {
        RAISE_ERROR(BADARG_ATOM);
    }
    char *name = string_arg(argv[0]);
    if (IS_NULL_PTR(name)) {
        RAISE_ERROR(BADARG_ATOM);
    }
    strip_local_suffix(name);

    esp_ip4_addr_t addr = { 0 };
    esp_err_t err = mdns_query_a(name, timeout, &addr);
    free(name);
    if (err != ESP_OK) {
        return error_tuple(ctx, esp_err_reason(err));
    }

    if (UNLIKELY(memory_ensure_free(ctx, TUPLE_SIZE(2) + TUPLE_SIZE(4)) != MEMORY_GC_OK)) {
        RAISE_ERROR(OUT_OF_MEMORY_ATOM);
    }
    term ip = make_ip4_tuple(addr.addr, &ctx->heap);
    term t = term_alloc_tuple(2, &ctx->heap);
    term_put_tuple_element(t, 0, OK_ATOM);
    term_put_tuple_element(t, 1, ip);
    return t;
}

static size_t string_heap_size(const char *s)
{
    return IS_NULL_PTR(s) ? 0 : term_binary_heap_size(strlen(s));
}

static term string_or_undefined(const char *s, Context *ctx)
{
    if (IS_NULL_PTR(s)) {
        return UNDEFINED_ATOM;
    }
    return term_from_literal_binary(s, strlen(s), &ctx->heap, ctx->global);
}

// Erlang term order of binaries: bytes, then length
static int compare_keys(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    int c = memcmp(a, b, la < lb ? la : lb);
    if (c != 0) {
        return c;
    }
    return la < lb ? -1 : (la > lb ? 1 : 0);
}

// Indexes of the TXT items of `r`, sorted by key (AtomVM wants sorted map keys), without duplicate
// keys (the first one is kept). Returns their number, or -1 (no memory).
static int sorted_txt(const mdns_result_t *r, size_t **out)
{
    size_t n = r->txt_count;
    size_t *idx = malloc((n > 0 ? n : 1) * sizeof(size_t));
    if (IS_NULL_PTR(idx)) {
        return -1;
    }
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const char *key = r->txt[i].key;
        if (IS_NULL_PTR(key)) {
            continue;
        }
        // insertion sort: TXT records are small
        size_t pos = count;
        bool dup = false;
        while (pos > 0) {
            int c = compare_keys(r->txt[idx[pos - 1]].key, key);
            if (c == 0) {
                dup = true;
                break;
            }
            if (c < 0) {
                break;
            }
            pos--;
        }
        if (dup) {
            continue;
        }
        memmove(idx + pos + 1, idx + pos, (count - pos) * sizeof(size_t));
        idx[pos] = i;
        count++;
    }
    *out = idx;
    return (int) count;
}

static size_t txt_value_len(const mdns_result_t *r, size_t i)
{
    if (IS_NULL_PTR(r->txt[i].value)) {
        return 0;
    }
    if (!IS_NULL_PTR(r->txt_value_len)) {
        return r->txt_value_len[i];
    }
    return strlen(r->txt[i].value);
}

static void free_txt_indexes(size_t **txt_idx, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(txt_idx[i]);
    }
    free(txt_idx);
}

// mdns:browse(Type, Proto, TimeoutMs) -> {ok, [Service]} | {error, Reason}
//
// Service = #{addresses => [ip_address()], hostname => binary() | undefined,
//             instance => binary() | undefined, port => integer(), txt => #{binary() => binary()}}
// Waits for TimeoutMs and returns every answer received meanwhile (one per interface and IP version).
static term nif_browse(Context *ctx, int argc, term argv[])
{
    UNUSED(argc);
    uint32_t timeout;
    if (!timeout_arg(argv[2], &timeout)) {
        RAISE_ERROR(BADARG_ATOM);
    }
    char *type = string_arg(argv[0]);
    char *proto = string_arg(argv[1]);
    if (IS_NULL_PTR(type) || IS_NULL_PTR(proto)) {
        free(type);
        free(proto);
        RAISE_ERROR(BADARG_ATOM);
    }

    mdns_result_t *results = NULL;
    esp_err_t err = mdns_query_ptr(type, proto, timeout, BROWSE_MAX_RESULTS, &results);
    free(type);
    free(proto);
    if (err != ESP_OK) {
        return error_tuple(ctx, esp_err_reason(err));
    }

    // heap needed, and the sorted TXT keys of every answer
    size_t n = 0;
    for (mdns_result_t *r = results; r; r = r->next) {
        n++;
    }
    size_t **txt_idx = calloc(n > 0 ? n : 1, sizeof(size_t *));
    int *txt_n = calloc(n > 0 ? n : 1, sizeof(int));
    bool oom = IS_NULL_PTR(txt_idx) || IS_NULL_PTR(txt_n);
    size_t needed = TUPLE_SIZE(2);
    size_t k = 0;
    for (mdns_result_t *r = results; !oom && r; r = r->next, k++) {
        needed += CONS_SIZE + TERM_MAP_SIZE(5) + string_heap_size(r->instance_name)
            + string_heap_size(r->hostname);
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            needed += CONS_SIZE + TUPLE_SIZE(8);
        }
        txt_n[k] = sorted_txt(r, &txt_idx[k]);
        if (txt_n[k] < 0) {
            oom = true;
            break;
        }
        needed += TERM_MAP_SIZE(txt_n[k]);
        for (int j = 0; j < txt_n[k]; j++) {
            size_t i = txt_idx[k][j];
            needed += term_binary_heap_size(strlen(r->txt[i].key))
                + term_binary_heap_size(txt_value_len(r, i));
        }
    }
    if (!oom && UNLIKELY(memory_ensure_free(ctx, needed) != MEMORY_GC_OK)) {
        oom = true;
    }
    if (oom) {
        if (!IS_NULL_PTR(txt_idx)) {
            free_txt_indexes(txt_idx, n);
        }
        free(txt_n);
        mdns_query_results_free(results);
        RAISE_ERROR(OUT_OF_MEMORY_ATOM);
    }

    GlobalContext *glb = ctx->global;
    // map keys, in term order
    term k_addresses = make_atom(glb, "addresses");
    term k_hostname = make_atom(glb, "hostname");
    term k_instance = make_atom(glb, "instance");
    term k_port = make_atom(glb, "port");
    term k_txt = make_atom(glb, "txt");

    term list = term_nil();
    k = 0;
    for (mdns_result_t *r = results; r; r = r->next, k++) {
        term addresses = term_nil();
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            term ip;
            if (a->addr.type == ESP_IPADDR_TYPE_V6) {
                // 8 groups of 16 bits; the address bytes are in network order in memory
                const uint8_t *b = (const uint8_t *) a->addr.u_addr.ip6.addr;
                ip = term_alloc_tuple(8, &ctx->heap);
                for (int i = 0; i < 8; i++) {
                    term_put_tuple_element(ip, i, term_from_int((b[2 * i] << 8) | b[2 * i + 1]));
                }
            } else {
                ip = make_ip4_tuple(a->addr.u_addr.ip4.addr, &ctx->heap);
            }
            addresses = term_list_prepend(ip, addresses, &ctx->heap);
        }

        term txt = term_alloc_map(txt_n[k], &ctx->heap);
        for (int j = 0; j < txt_n[k]; j++) {
            size_t i = txt_idx[k][j];
            const char *key = r->txt[i].key;
            const char *value = IS_NULL_PTR(r->txt[i].value) ? "" : r->txt[i].value;
            term_set_map_assoc(txt, j, term_from_literal_binary(key, strlen(key), &ctx->heap, glb),
                term_from_literal_binary(value, txt_value_len(r, i), &ctx->heap, glb));
        }

        term map = term_alloc_map(5, &ctx->heap);
        term_set_map_assoc(map, 0, k_addresses, addresses);
        term_set_map_assoc(map, 1, k_hostname, string_or_undefined(r->hostname, ctx));
        term_set_map_assoc(map, 2, k_instance, string_or_undefined(r->instance_name, ctx));
        term_set_map_assoc(map, 3, k_port, term_from_int(r->port));
        term_set_map_assoc(map, 4, k_txt, txt);
        list = term_list_prepend(map, list, &ctx->heap);
    }

    free_txt_indexes(txt_idx, n);
    free(txt_n);
    mdns_query_results_free(results);

    term t = term_alloc_tuple(2, &ctx->heap);
    term_put_tuple_element(t, 0, OK_ATOM);
    term_put_tuple_element(t, 1, list);
    return t;
}

// ---------------------------------------------------------------------------------------------
// Registration

#define DEFINE_NIF(fun)                   \
    static const struct Nif fun##_def = { \
        .base.type = NIFFunctionType,     \
        .nif_ptr = fun                    \
    };

DEFINE_NIF(nif_start)
DEFINE_NIF(nif_stop)
DEFINE_NIF(nif_add_service)
DEFINE_NIF(nif_remove_service)
DEFINE_NIF(nif_query_host)
DEFINE_NIF(nif_browse)

static const struct
{
    const char *name;
    const struct Nif *nif;
} nif_table[] = {
    { "mdns:start/1", &nif_start_def },
    { "mdns:start/2", &nif_start_def },
    { "mdns:stop/0", &nif_stop_def },
    { "mdns:add_service/5", &nif_add_service_def },
    { "mdns:remove_service/2", &nif_remove_service_def },
    { "mdns:query_host/1", &nif_query_host_def },
    { "mdns:query_host/2", &nif_query_host_def },
    { "mdns:browse/3", &nif_browse_def },
};

static const struct Nif *mdns_nif_get_nif(const char *nifname)
{
    if (strncmp(nifname, "mdns:", 5) != 0) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(nif_table) / sizeof(nif_table[0]); i++) {
        if (!strcmp(nif_table[i].name, nifname)) {
            return nif_table[i].nif;
        }
    }
    return NULL;
}

REGISTER_NIF_COLLECTION(atomvm_mdns, NULL, NULL, mdns_nif_get_nif)
