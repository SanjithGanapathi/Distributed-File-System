#ifndef HASHTABLE_H
#define HASHTABLE_H

#include "libraries.h"
/*
 * --- Strategy ---
 * f(filename) -> FileMetadata
 * g(username) -> permission
 *
 * 'f' is a robust hash table (struct HashTable) with separate chaining.
 * 'g' is a simple linked list (struct PermissionEntry) for memory efficiency.
 */

// --- Inner Map 'g' (Permissions) ---

/**
 * @brief A node in the permissions linked list (map 'g').
 * Maps a username to a specific permission level.
 */
struct PermissionEntry {
    char* username;
    int permission; // e.g., 0=None, 1=Read, 2=Read/write, 3-owner
    struct PermissionEntry* next;
};


// --- Main Value Struct ---

/**
 * @brief The "value" in our main hash table.
 * Contains all metadata for a given file.
 */
struct FileMetadata {
    char* storage_server_ip;
    int ss_client_port;
    int ss_ns_port;
    time_t time_of_creation;
    time_t last_edit_time;
    char* creator_username;
    int filesize;
    /**
     * @brief The head of the permissions list (map 'g').
     * If NULL, no specific permissions are set.
     */
    struct PermissionEntry* permissions_head;
    /* Replica storage server — NULL/0 if not replicated */
    char* replica_ss_ip;
    int   replica_ss_client_port;
    int   replica_ss_ns_port;
};


// --- Outer Map 'f' (Main Hash Table) ---

/**
 * @brief A node in the main hash table's chain (map 'f').
 */
struct HashNode {
    char* key;                // The filename
    struct FileMetadata value;    // The file's metadata
    struct HashNode* next;    // Pointer for separate chaining
};

/**
 * @brief The main hash table manager.
 */
struct HashTable {
    int size;                // Number of buckets
    int count;               // Total number of key-value pairs
    struct HashNode** buckets; // The array of bucket pointers
};


// --- Public API Functions ---

/**
 * @brief Creates a new, empty hash table.
 * @param size The initial number of buckets. Will use a default if <= 0.
 * @return A pointer to the new HashTable, or NULL on failure.
 */
struct HashTable* ht_create(int size);

/**
 * @brief Frees all memory associated with the hash table.
 * This includes all nodes, keys, and inner permission lists.
 * @param table The hash table to free.
 */
void ht_free(struct HashTable* table);

/**
 * @brief Gets a pointer to the metadata for a given key (filename).
 * This is your main 'f(filename)' read function.
 *
 * @param table The hash table.
 * @param key The filename to look up.
 * @return A pointer to the 'struct FileMetadata' if found, or NULL if not found.
 */
struct FileMetadata* ht_get(struct HashTable* table, const char* key);

/**
 * @brief Inserts a new key (filename) or retrieves the existing one.
 * This is your main "write" access function.
 *
 * If the key already exists, it returns a pointer to its existing metadata.
 * If the key does not exist, it creates a new entry, initializes it,
 * and returns a pointer to the new metadata.
 *
 * @param table The hash table.
 * @param key The filename to insert/get.
 * @return A pointer to the 'struct FileMetadata' for this key, or NULL on failure.
 */
struct FileMetadata* ht_insert(struct HashTable* table, const char* key);

/**
 * @brief Deletes a key-value pair from the hash table.
 * Frees all associated memory for the key, its metadata, and its permissions list.
 * @param table The hash table.
 * @param key The filename to delete.
 * @return 1 on success, 0 if the key was not found.
 */
int ht_delete(struct HashTable* table, const char* key);


// --- Permissions 'g' API Functions ---

/**
 * @brief Sets a permission for a user on a specific file.
 * If the user already has a permission, it is updated.
 * If not, a new permission entry is created.
 *
 * @param meta A pointer to the 'struct FileMetadata' (obtained from ht_get or ht_insert).
 * @param username The user to set permission for.
 * @param permission The permission level to set.
 * @return 1 on success, 0 on memory allocation failure.
 */
int permissions_set(struct FileMetadata* meta, const char* username, int permission);

/**
 * @brief Gets the permission level for a user on a specific file.
 *
 * @param meta A pointer to the 'struct FileMetadata'.
 * @param username The user to check.
 * @return The user's permission level, or 0 (No Access) if not found.
 */
int permissions_get(struct FileMetadata* meta, const char* username);

/**
 * @brief Removes a user's permission entry from a specific file.
 * @param meta A pointer to the 'struct FileMetadata'.
 * @param username The user to remove.
 * @return 1 if removed, 0 if not found.
 */
int permissions_remove(struct FileMetadata* meta, const char* username);


#endif // HASHTABLE_H