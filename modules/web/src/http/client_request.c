#include "http/client_request.h"
#include "blue-bird/web/http/message.h"

#include "blue-bird/utils/platform.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>

static void _bb_replace_string(char **dst, const char *src)
{
    if (*dst)
    {
        free(*dst);
        *dst = NULL;
    }

    if (src)
    {
        *dst = bb_strdup(src);
    }
}

void bb_client_request_init(bb_client_request_t *req)
{
    if (!req)
    {
        return;
    }

    req->msg = bb_message_create();

    req->method = NULL;
    req->url = NULL;

    req->scheme = NULL;
    req->host = NULL;
    req->port = -1;
    req->path = NULL;
}

void bb_client_request_destroy(bb_client_request_t *req)
{
    if (!req)
    {
        return;
    }
    if (req->msg)
    {
        bb_message_destroy(req->msg);
        req->msg = NULL;
    }
    bb_client_request_reset(req);
}

void bb_client_request_reset(bb_client_request_t *req)
{
    if (!req)
    {
        return;
    }
    if (req->msg)
    {
        bb_message_reset(req->msg);
    }
    if (req->method)
    {
        free(req->method);
        req->method = NULL;
    }
    if (req->url)
    {
        free(req->url);
        req->url = NULL;
    }
    if (req->scheme)
    {
        free(req->scheme);
        req->scheme = NULL;
    }
    if (req->host)
    {
        free(req->host);
        req->host = NULL;
    }
    if (req->path)
    {
        free(req->path);
        req->path = NULL;
    }
    req->port = -1;
}

void bb_client_request_set_method(bb_client_request_t *req, const char *method)
{
    if (!req) return;

    if (req->method) {
        free(req->method);
        req->method = NULL;
    }

    if (!method) return;

    req->method = bb_strdup(method);
}

static char *_bb_copy_range(const char *begin, const char *end)
{
    size_t length = (size_t)(end - begin);
    char *copy = malloc(length + 1);
    if (!copy) return NULL;
    memcpy(copy, begin, length);
    copy[length] = '\0';
    return copy;
}

static int _bb_valid_hostname(const char *host, size_t length)
{
    if (length == 0) return 0;
    for (size_t i = 0; i < length; ++i)
    {
        unsigned char c = (unsigned char)host[i];
        if (isspace(c) || c < 0x21 || c == '/' || c == '?' || c == '#' || c == '@')
            return 0;
    }
    return 1;
}

void bb_client_request_set_url(bb_client_request_t *req, const char *url)
{
    if (!req) return;

    _bb_replace_string(&req->url, url);
    free(req->scheme);
    free(req->host);
    free(req->path);
    req->scheme = NULL;
    req->host = NULL;
    req->path = NULL;
    req->port = -1;

    if (!url || !*url) return;

    /* Preserve the existing relative-target behavior. */
    if (url[0] == '/')
    {
        const char *fragment = strchr(url, '#');
        req->path = _bb_copy_range(url, fragment ? fragment : url + strlen(url));
        return;
    }

    const char *scheme_end = strstr(url, "://");
    if (!scheme_end)
    {
        /* A relative request target is not an absolute network URL. */
        const char *fragment = strchr(url, '#');
        req->path = _bb_copy_range(url, fragment ? fragment : url + strlen(url));
        return;
    }

    if (scheme_end == url) return;
    req->scheme = _bb_copy_range(url, scheme_end);
    if (!req->scheme) return;
    for (char *p = req->scheme; *p; ++p)
        *p = (char)tolower((unsigned char)*p);

    if (strcmp(req->scheme, "http") == 0)
        req->port = 80;
    else if (strcmp(req->scheme, "https") == 0)
        req->port = 443;
    else
    {
        free(req->scheme);
        req->scheme = NULL;
        return;
    }

    const char *authority = scheme_end + 3;
    const char *authority_end = authority + strcspn(authority, "/?#");
    if (authority == authority_end || memchr(authority, '@', (size_t)(authority_end - authority)))
        goto invalid;

    const char *host_begin = authority;
    const char *host_end = authority_end;
    const char *port_begin = NULL;

    if (*host_begin == '[')
    {
        const char *close = memchr(host_begin + 1, ']', (size_t)(authority_end - host_begin - 1));
        if (!close || close == host_begin + 1) goto invalid;
        host_begin++;
        host_end = close;
        char *ipv6_literal = _bb_copy_range(host_begin, host_end);
        if (!ipv6_literal) goto invalid;
        struct in6_addr parsed_ipv6;
        int valid_ipv6 = inet_pton(AF_INET6, ipv6_literal, &parsed_ipv6) == 1;
        free(ipv6_literal);
        if (!valid_ipv6) goto invalid;
        if (close + 1 < authority_end)
        {
            if (close[1] != ':') goto invalid;
            port_begin = close + 2;
        }
    }
    else
    {
        const char *colon = memchr(authority, ':', (size_t)(authority_end - authority));
        if (colon)
        {
            /* Unbracketed IPv6 literals are ambiguous and rejected. */
            if (memchr(colon + 1, ':', (size_t)(authority_end - colon - 1))) goto invalid;
            host_end = colon;
            port_begin = colon + 1;
        }
    }

    if (!_bb_valid_hostname(host_begin, (size_t)(host_end - host_begin))) goto invalid;
    req->host = _bb_copy_range(host_begin, host_end);
    if (!req->host) goto invalid;

    if (port_begin)
    {
        if (port_begin >= authority_end) goto invalid;
        for (const char *p = port_begin; p < authority_end; ++p)
            if (!isdigit((unsigned char)*p)) goto invalid;
        errno = 0;
        char *endptr = NULL;
        long port = strtol(port_begin, &endptr, 10);
        if (errno || endptr != authority_end || port < 1 || port > 65535) goto invalid;
        req->port = (int)port;
    }

    /* Fragments are client-side only; query-only targets need a leading '/'. */
    const char *target = authority_end;
    const char *fragment = strchr(target, '#');
    const char *target_end = fragment ? fragment : url + strlen(url);
    if (target == target_end)
        req->path = bb_strdup("/");
    else if (*target == '?')
    {
        size_t length = (size_t)(target_end - target);
        req->path = malloc(length + 2);
        if (req->path)
        {
            req->path[0] = '/';
            memcpy(req->path + 1, target, length);
            req->path[length + 1] = '\0';
        }
    }
    else
        req->path = _bb_copy_range(target, target_end);

    if (!req->path) goto invalid;
    return;

invalid:
    free(req->scheme); req->scheme = NULL;
    free(req->host); req->host = NULL;
    free(req->path); req->path = NULL;
    req->port = -1;
}

const char *bb_client_request_get_url(bb_client_request_t *req)
{
    return req ? req->url : NULL;
}

const char *bb_client_request_get_scheme(bb_client_request_t *req)
{
    return req ? req->scheme : NULL;
}

const char *bb_client_request_get_host(bb_client_request_t *req)
{
    return req ? req->host : NULL;
}

int bb_client_request_get_port(bb_client_request_t *req)
{
    return req ? req->port : -1;
}

const char *bb_client_request_get_path(bb_client_request_t *req)
{
    return req ? req->path : NULL;
}
