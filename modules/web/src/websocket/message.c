#include "websocket/message_internal.h"

#include <blue-bird/utils/platform.h>

#include <stdlib.h>
#include <stdint.h>
#include <string.h>

bb_ws_message_t *bb_ws_message_create(bb_ws_message_type_t type, const void *data, size_t length)
{
    bb_ws_message_t *message = calloc(1, sizeof(*message));
    if (!message || (length > 0 && !data))
    {
        free(message);
        return NULL;
    }
    message->data = NULL;
    message->type = type;
    message->length = length;

    if (length > 0 || type == BB_WS_MESSAGE_TEXT)
    {
        size_t allocation = length;
        if (type == BB_WS_MESSAGE_TEXT)
        {
            if (length == SIZE_MAX)
            {
                free(message);
                return NULL;
            }
            allocation = length + 1;
        }
        message->data = malloc(allocation ? allocation : 1);
        if (!message->data)
        {
            free(message);
            return NULL;
        }
        if (length)
            memcpy(message->data, data, length);
        if (type == BB_WS_MESSAGE_TEXT)
            ((char *)message->data)[length] = '\0';
    }
    return message;
}

void bb_ws_message_destroy(bb_ws_message_t *message)
{
    if (!message)
    {
        return;
    }
    if (message->data)
    {
        free(message->data);
    }
    free(message);
}

bb_ws_message_type_t bb_ws_message_get_type(const bb_ws_message_t *message)
{
    return message->type;
}

void *bb_ws_message_get_data(const bb_ws_message_t *message)
{
    return message->data;
}

size_t bb_ws_message_get_length(const bb_ws_message_t *message)
{
    return message->length;
}
