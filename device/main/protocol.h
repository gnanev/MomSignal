#pragma once

#include <stddef.h>

/** Allocate a JSON document describing the current device state. */
char *protocol_create_status_json(void);

/** Parse a client message and allocate the corresponding JSON response. */
char *protocol_handle_message(const char *message, size_t length);

/** Clears ringing state and switches the LED off. */
void protocol_reset_phone_state(void);

/** Release JSON returned by this module. */
void protocol_free(char *message);
