/* Compiles actual generated .c files and drives the existing router with
 * real sessions. No generated handler or authorization check is mocked. */
#include "SecuredTaskResource_resource.generated.h"
#include "ArchiveResource_resource.generated.h"
#include "TaskAccess_policy.generated.h"

#include <blue-bird/error/assert.h>
#include "server_internal.h"
#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#include "raw_http.h"
#endif

static unsigned int handler_calls;
static unsigned int extraction_calls;
static unsigned int role_calls;
static int lookup_failure;

const char *TaskAccess_session_id(bb_request_t *req)
{
    ++extraction_calls;
    /* Test transport only: the credential still must exist in the real store. */
    return bb_request_get_header(req, "X-Test-Session");
}

int TaskAccess_user_has_role(const char *user_id, const char *role)
{
    ++role_calls;
    /* Trusted test fixture membership, never derived from a request header.
     * A failed admin query must deny even if editor membership is valid. */
    if (lookup_failure && !strcmp(role, "admin")) return lookup_failure == 1 ? -1 : 2;
    return !strcmp(user_id, role);
}

static bb_error_t application_operation(bb_request_t *req, bb_response_t *res, int item)
{
    ++handler_calls;
    if (item) {
        const char *id = bb_request_get_param(req, "id");
        BB_ASSERT(id && !strcmp(id, "task-1"));
    }
    bb_response_set_status(res, 200);
    bb_response_set_body(res, "application operation");
    return BB_SUCCESS();
}

bb_error_t SecuredTaskResource_list_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 0); }
bb_error_t SecuredTaskResource_create_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 0); }
bb_error_t SecuredTaskResource_get_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 1); }
bb_error_t SecuredTaskResource_update_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 1); }
bb_error_t SecuredTaskResource_delete_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 1); }
/* No hooks for default/explicit deny: they must not even be referenced. */
bb_error_t ArchiveResource_get_handler(bb_request_t *req, bb_response_t *res)
{ return application_operation(req, res, 1); }

static void check_route(bb_server_t *server, const char *method, const char *path,
                        const char *id, int status, int allow)
{
    unsigned int before = handler_calls;
    bb_request_t *req = bb_request_server_create();
    bb_response_t *res = bb_response_create();
    BB_ASSERT(req && res);
    bb_request_set_method(req, method);
    bb_request_set_path(req, path);
    if (id) bb_request_set_header(req, "X-Test-Session", id);
    bb_request_set_header(req, "X-Role", "admin"); /* untrusted claim has no effect */
    bb_route_t *route = bb_route_list_match(server->route_list, req);
    BB_ASSERT(route && bb_route_get_type(route) == BB_ROUTE_HTTP);
    bb_error_t err = bb_route_run_http_handler(route, req, res);
    BB_ASSERT(BB_FAILED(err) == !allow);
    BB_ASSERT(bb_response_get_status(res) == status);
    BB_ASSERT(handler_calls == before + (unsigned int)allow);
    if (!allow) {
        BB_ASSERT(!strcmp(bb_response_get_body(res), status == 401 ? "Unauthorized" : "Forbidden"));
        BB_ASSERT(!strcmp(bb_response_get_header(res, "Cache-Control"), "no-store"));
    }
    bb_request_destroy(req);
    bb_response_destroy(res);
}

#ifndef _WIN32
static void noop(bb_task_t *task, void *data) { (void)task; (void)data; }

static void check_http(bb_runtime_t *runtime, int port, const char *method, const char *path,
                       const char *id, int status, int allowed)
{
    char request[512];
    snprintf(request, sizeof(request), "%s %s HTTP/1.1\r\nHost: localhost\r\n"
             "Connection: close\r\nContent-Length: 0\r\n%s%s%s\r\n",
             method, path, id ? "X-Test-Session: " : "", id ? id : "", id ? "\r\n" : "");
    int fd = raw_client_open(port);
    unsigned int before = handler_calls;
    client_send(fd, request);
    stream_t stream = {0};
    BB_ASSERT(await_responses(runtime, fd, &stream, 1, false, 2000));
    response_t response;
    BB_ASSERT(stream_response(&stream, 0, false, &response));
    BB_ASSERT(response.status == status);
    BB_ASSERT(body_is(&response, allowed ? "application operation" : status == 401 ? "Unauthorized" : "Forbidden"));
    BB_ASSERT(handler_calls == before + (unsigned int)allowed);
    close(fd);
}
#endif

int main(void)
{
    bb_runtime_t *runtime = bb_runtime_create();
    BB_ASSERT(runtime);
    bb_server_t *server = bb_server_create_on_runtime(runtime, 0);
    BB_ASSERT(server);
    SecuredTaskResource_register_routes(server);
    ArchiveResource_register_routes(server);

    bb_session_t editor, admin, outsider, expired, revoked;
    BB_ASSERT(!BB_FAILED(bb_session_create("editor", 3600, &editor)));
    BB_ASSERT(!BB_FAILED(bb_session_create("admin", 3600, &admin)));
    BB_ASSERT(!BB_FAILED(bb_session_create("guest", 3600, &outsider)));
    BB_ASSERT(!BB_FAILED(bb_session_create("admin", 0, &expired)));
    BB_ASSERT(!BB_FAILED(bb_session_create("admin", 3600, &revoked)));
    BB_ASSERT(!BB_FAILED(bb_session_destroy(revoked.id)));

    check_route(server, "GET", "/api/tasks", NULL, 200, 1);
    check_route(server, "GET", "/api/tasks", "fake", 200, 1);
    BB_ASSERT(extraction_calls == 0 && role_calls == 0);
    check_route(server, "POST", "/api/tasks", NULL, 401, 0);
    check_route(server, "POST", "/api/tasks", "fake", 401, 0);
    char too_long[BB_SESSION_ID_SIZE + 1];
    memset(too_long, 'x', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';
    memcpy(too_long, admin.id, strlen(admin.id));
    check_route(server, "POST", "/api/tasks", too_long, 401, 0);
    check_route(server, "POST", "/api/tasks", expired.id, 401, 0);
    check_route(server, "POST", "/api/tasks", revoked.id, 401, 0);
    check_route(server, "POST", "/api/tasks", outsider.id, 200, 1);
    check_route(server, "GET", "/api/tasks/task-1", NULL, 401, 0);
    check_route(server, "GET", "/api/tasks/task-1", outsider.id, 200, 1);
    BB_ASSERT(role_calls == 0);

    check_route(server, "PUT", "/api/tasks/task-1", NULL, 401, 0);
    check_route(server, "PUT", "/api/tasks/task-1", outsider.id, 403, 0);
    check_route(server, "PUT", "/api/tasks/task-1", editor.id, 200, 1);
    check_route(server, "PUT", "/api/tasks/task-1", admin.id, 200, 1);
    lookup_failure = 1;
    check_route(server, "PUT", "/api/tasks/task-1", editor.id, 403, 0);
    lookup_failure = 2; /* unexpected positive result is not a grant */
    check_route(server, "PUT", "/api/tasks/task-1", editor.id, 403, 0);
    lookup_failure = 0;
    check_route(server, "DELETE", "/api/tasks/task-1", editor.id, 403, 0);
    check_route(server, "DELETE", "/api/tasks/task-1", admin.id, 200, 1);

    unsigned int extraction_before = extraction_calls, role_before = role_calls;
    check_route(server, "GET", "/api/archive", NULL, 403, 0); /* implicit denial */
    check_route(server, "DELETE", "/api/archive/task-1", admin.id, 403, 0);
    BB_ASSERT(extraction_calls == extraction_before && role_calls == role_before);
    check_route(server, "GET", "/api/archive/task-1", admin.id, 403, 0); /* ungranted permission */

    /* Exercise real HTTP dispatch, not just the handler callback, on POSIX. */
#ifndef _WIN32
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    BB_ASSERT(getsockname(server->async_conn->connection->fd, (struct sockaddr *)&addr, &len) == 0);
    int port = ntohs(addr.sin_port);
    BB_ASSERT(port > 0);
    bb_runtime_set_running(runtime);
    BB_ASSERT(bb_runtime_set_interval(runtime, 1, noop, NULL));
    BB_ASSERT(!BB_FAILED(bb_server_start(server)));
    check_http(runtime, port, "GET", "/api/tasks", NULL, 200, 1);
    check_http(runtime, port, "PUT", "/api/tasks/task-1", NULL, 401, 0);
    check_http(runtime, port, "PUT", "/api/tasks/task-1", outsider.id, 403, 0);
    check_http(runtime, port, "PUT", "/api/tasks/task-1", editor.id, 200, 1);
    check_http(runtime, port, "DELETE", "/api/archive/task-1", admin.id, 403, 0);
#endif
    BB_ASSERT(!BB_FAILED(bb_session_destroy(editor.id)));
    BB_ASSERT(!BB_FAILED(bb_session_destroy(admin.id)));
    BB_ASSERT(!BB_FAILED(bb_session_destroy(outsider.id)));
    BB_ASSERT(!BB_FAILED(bb_session_cleanup_expired()));
    bb_server_destroy(server);
    bb_runtime_destroy(runtime);
    puts("Generated security integration passed");
    return 0;
}
