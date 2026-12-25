#ifndef RUNTIME_HTTP_H
#define RUNTIME_HTTP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int32_t runtime_http_init(void);
int32_t runtime_http_term(void);

int32_t runtime_http_create_template(int32_t http_ctx, const char *name, int32_t version, int32_t auto_redirect);
int32_t runtime_http_delete_template(int32_t tmpl);

int32_t runtime_http_create_connection(int32_t tmpl, const char *url, int32_t keep_alive);
int32_t runtime_http_delete_connection(int32_t conn);

int32_t runtime_http_create_request(int32_t conn, int32_t method, const char *path, uint64_t content_length);
int32_t runtime_http_create_request2(int32_t conn, const char *method, const char *path, uint64_t content_length);
int32_t runtime_http_delete_request(int32_t req);

int32_t runtime_http_set_request_content_length(int32_t req, uint64_t length);
int32_t runtime_http_add_request_header(int32_t req, const char *name, const char *value, int32_t mode);
int32_t runtime_http_send_request(int32_t req, const void *post_data, size_t size);
int32_t runtime_http_abort_request(int32_t req);

int32_t runtime_http_get_status_code(int32_t req, int32_t *status_code);
int32_t runtime_http_get_response_content_length(int32_t req, int32_t *result, uint64_t *content_length);
int32_t runtime_http_read_data(int32_t req, void *data, uint64_t size);
int32_t runtime_http_get_all_response_headers(int32_t req, char **headers, uint64_t *length);
/* PS4-faithful: parses a header blob (as returned by get_all_response_headers).
 * Sets *value to a pointer INSIDE the blob (not NUL-terminated) and *length to
 * the trimmed value length. Returns >0 (end offset) on success, or a negative
 * 0x8043xxxx error when the header is missing/invalid. */
int32_t runtime_http_parse_response_header(const char *blob, uint64_t blob_len, const char *name,
                                           const char **value, uint64_t *length);

int32_t runtime_http_create_epoll(int32_t ctx, void **handle);
int32_t runtime_http_destroy_epoll(void *handle);
int32_t runtime_http_set_epoll(void *handle, int32_t req, void *user_data);
int32_t runtime_http_unset_epoll(void *handle, int32_t req);
int32_t runtime_http_wait_request(void *handle, void *events, int32_t max_events, int64_t timeout_usec);

/* The port's own signed requests to the RyuNET server (runtime_friends.c). */
int runtime_ryunet_proof(const char *method, const char *target, char *out, size_t out_size);
/* runtime_save_inventory.c: the game adds the server's items to its save's (login header "save-gp"). */
int runtime_save_inventory_merge(void);
int runtime_ryunet_request(const char *method, const char *target, char *body, size_t body_size);
/* This thread's last runtime_ryunet_request: when its request went out, once connected (CLOCK_MONOTONIC ms;
 * 0 none). A round trip timed from here leaves out a slow connect, for placing the server's clock. */
uint64_t runtime_ryunet_last_sent_ms(void);
/* Milliseconds to add to CLOCK_MONOTONIC for track cycles, 0 if unavailable. */
int64_t runtime_track_offset(int private_room,uint64_t now);
int64_t runtime_track_epoch(int private_room,uint64_t since);
/* The item-box rules id the game plays with since it applied rules while running (runtime_item_lead.c,
 * GET /ryunet/items/live): logins say it (X-RyuNET-Items) instead of the startup's BB_ITEM_RULES_ID. */
void runtime_items_id_set(const char *id);
int runtime_items_id(char *out, size_t size);
/* What this launch plays online with: "clean", "characters", "modified" or "unknown"
 * (scripts/online_content.py; logins say it, X-RyuNET-Content). */
const char *runtime_online_content(void);
/* The port's new tracks are loaded as in every other player's game (runtime_file.c). */
int runtime_port_content_ok(void);
/* A signed request to the RyuNET server with a binary body (size bytes of data, may be 0) and a
 * binary answer of up to max_reply bytes, malloc'd in *reply (free it; NULL when none). The HTTP
 * status, 0 when the server could not be reached. */
int runtime_ryunet_transfer(const char *method, const char *target, const void *data, size_t size,
                            char **reply, size_t *reply_size, size_t max_reply);

#ifdef __cplusplus
}
#endif

#endif /* RUNTIME_HTTP_H */
