#include "auth.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/md.h"
#include <string.h>

static const char *TAG = "auth";

#define SALT_LEN 16
#define HASH_LEN 32
#define PBKDF2_ITERATIONS 10000
#define NVS_NAMESPACE "auth"

static uint8_t s_salt[SALT_LEN];
static uint8_t s_hash[HASH_LEN];
static char s_password[AUTH_PASSWORD_LEN + 1];
static bool s_initialized = false;

static const char CHARSET[] = "abcdefghjkmnpqrstuvwxyzABCDEFGHJKMNPQRSTUVWXYZ23456789";
#define CHARSET_LEN (sizeof(CHARSET) - 1)

static void generate_random_password(char *out, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        out[i] = CHARSET[esp_random() % CHARSET_LEN];
    }
    out[len] = '\0';
}

static void hash_password(const char *password, const uint8_t *salt, uint8_t *out_hash)
{
    mbedtls_pkcs5_pbkdf2_hmac_ext(
        MBEDTLS_MD_SHA256,
        (const unsigned char *)password, strlen(password),
        salt, SALT_LEN,
        PBKDF2_ITERATIONS,
        HASH_LEN, out_hash);
}

void auth_init(void)
{
    if (s_initialized) return;
    
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    
    if (err == ESP_OK) {
        size_t salt_len = SALT_LEN;
        size_t hash_len = HASH_LEN;
        
        if (nvs_get_blob(handle, "salt", s_salt, &salt_len) == ESP_OK &&
            nvs_get_blob(handle, "hash", s_hash, &hash_len) == ESP_OK) {
            ESP_LOGI(TAG, "Loaded credentials from NVS");
            s_initialized = true;
        }
        nvs_close(handle);
    }
}

bool auth_has_password(void)
{
    return s_initialized;
}

const char* auth_generate_password(void)
{
    // Generate random salt
    esp_fill_random(s_salt, SALT_LEN);
    
    // Generate random password
    generate_random_password(s_password, AUTH_PASSWORD_LEN);
    
    // Hash it
    hash_password(s_password, s_salt, s_hash);
    
    // Store in NVS
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_blob(handle, "salt", s_salt, SALT_LEN);
        nvs_set_blob(handle, "hash", s_hash, HASH_LEN);
        nvs_commit(handle);
        nvs_close(handle);
        ESP_LOGI(TAG, "New credentials saved");
    }
    
    s_initialized = true;
    return s_password;
}

bool auth_verify(const char *password)
{
    if (!s_initialized) return false;
    
    uint8_t attempt_hash[HASH_LEN];
    hash_password(password, s_salt, attempt_hash);
    
    // Constant-time compare
    int diff = 0;
    for (int i = 0; i < HASH_LEN; i++) {
        diff |= s_hash[i] ^ attempt_hash[i];
    }
    
    return diff == 0;
}

void auth_clear(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_all(handle);
        nvs_commit(handle);
        nvs_close(handle);
    }
    
    memset(s_salt, 0, SALT_LEN);
    memset(s_hash, 0, HASH_LEN);
    memset(s_password, 0, sizeof(s_password));
    s_initialized = false;
    
    ESP_LOGI(TAG, "Credentials cleared");
}

bool auth_set_password(const char *password)
{
    if (!password || strlen(password) == 0) {
        return false;
    }
    
    // Generate new random salt
    esp_fill_random(s_salt, SALT_LEN);
    
    // Hash the new password
    hash_password(password, s_salt, s_hash);
    
    // Store in NVS
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_blob(handle, "salt", s_salt, SALT_LEN);
        nvs_set_blob(handle, "hash", s_hash, HASH_LEN);
        nvs_commit(handle);
        nvs_close(handle);
        ESP_LOGI(TAG, "Password updated");
    }
    
    s_initialized = true;
    return true;
}

const char* auth_change_password(const char *current, const char *new_password)
{
    if (!auth_verify(current)) {
        return NULL;
    }
    
    if (auth_set_password(new_password)) {
        return new_password;
    }
    return NULL;
}
