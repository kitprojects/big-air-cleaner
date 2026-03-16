#pragma once

#include <stdbool.h>
#include <stdint.h>

#define AUTH_PASSWORD_LEN 12  // random alphanumeric

// Initialize auth system, load or generate credentials
void auth_init(void);

// Check if password has been generated
bool auth_has_password(void);

// Generate new random password, store hash+salt in NVS
// Returns the plaintext password (caller must show to user ONCE)
const char* auth_generate_password(void);

// Verify a password attempt
bool auth_verify(const char *password);

// Clear stored credentials (called on factory reset)
void auth_clear(void);

// Change password (requires current password verification)
// Returns new password on success, NULL on failure
const char* auth_change_password(const char *current, const char *new_password);

// Set password directly (for user-chosen passwords)
bool auth_set_password(const char *password);
