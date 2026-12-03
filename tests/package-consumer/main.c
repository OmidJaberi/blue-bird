#include <blue-bird/error/error.h>
#include <blue-bird/runtime/runtime.h>
#include <blue-bird/web/server.h>

int main(void)
{
    bb_error_t ok = BB_SUCCESS();
    bb_server_t *server = bb_server_create(0);
    if (BB_FAILED(ok) || !server) {
        return 1;
    }

    bb_server_destroy(server);
    return 0;
}
