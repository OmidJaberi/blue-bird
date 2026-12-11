#include "http/client_request.h"
#include <blue-bird/error/assert.h>
#include <string.h>

static void expect_url(const char *url, const char *scheme, const char *host,
                       int port, const char *path)
{
    bb_client_request_t request;
    bb_client_request_init(&request);
    bb_client_request_set_url(&request, url);
    BB_ASSERT((scheme == NULL && bb_client_request_get_scheme(&request) == NULL) ||
              (scheme && bb_client_request_get_scheme(&request) &&
               strcmp(scheme, bb_client_request_get_scheme(&request)) == 0));
    BB_ASSERT((host == NULL && bb_client_request_get_host(&request) == NULL) ||
              (host && bb_client_request_get_host(&request) &&
               strcmp(host, bb_client_request_get_host(&request)) == 0));
    BB_ASSERT(bb_client_request_get_port(&request) == port);
    BB_ASSERT((path == NULL && bb_client_request_get_path(&request) == NULL) ||
              (path && bb_client_request_get_path(&request) &&
               strcmp(path, bb_client_request_get_path(&request)) == 0));
    bb_client_request_destroy(&request);
}

int main(void)
{
    expect_url("http://example.com", "http", "example.com", 80, "/");
    expect_url("HTTPS://example.com:8443/a/b?q=1#fragment", "https", "example.com", 8443, "/a/b?q=1");
    expect_url("https://example.com?x=1", "https", "example.com", 443, "/?x=1");
    expect_url("http://[::1]:8080/path", "http", "::1", 8080, "/path");
    expect_url("http://example.com:65535/", "http", "example.com", 65535, "/");
    expect_url("http://example.com:0/", NULL, NULL, -1, NULL);
    expect_url("http://example.com:65536/", NULL, NULL, -1, NULL);
    expect_url("http://example.com:abc/", NULL, NULL, -1, NULL);
    expect_url("ftp://example.com/", NULL, NULL, -1, NULL);
    expect_url("http:///missing-host", NULL, NULL, -1, NULL);
    expect_url("http://user@example.com/", NULL, NULL, -1, NULL);
    expect_url("http://[::1/path", NULL, NULL, -1, NULL);
    expect_url("http://[not-ipv6]/", NULL, NULL, -1, NULL);
    expect_url("/relative?q=1#fragment", NULL, NULL, -1, "/relative?q=1");
    return 0;
}
