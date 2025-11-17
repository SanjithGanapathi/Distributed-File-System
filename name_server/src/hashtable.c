#include "../include/hashtable.h"


// --- Internal Configuration ---

#define DEFAULT_INITIAL_SIZE 16
#define LOAD_FACTOR_THRESHOLD 0.75

// --- Internal Helper Prototypes ---

static unsigned long hash_function(const char* key, int table_size);
static void ht_resize(struct HashTable* table, int new_size);
static char* ht_strdup(const char* s);
static void free_permissions_list(struct PermissionEntry* head);

// --- String Duplication Helper ---

/**
 * @brief A safe, standard-C implementation of strdup.
 */
static char* ht_strdup(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s) + 1;
    char* new_s = malloc(len);
    if (!new_s) {
        perror("ht_strdup: malloc failed");
        return NULL;
    }
    memcpy(new_s, s, len);
    return new_s;
}

// --- Hashing Function (djb2) ---

/**
 * @brief The djb2 hash function.
 * @return An index into the buckets array.
 */
static unsigned long hash_function(const char* key, int table_size) {
    unsigned long hash = 5381;
    int c;

    while ((c = *key++)) {
        // hash = (hash * 33) + c
        hash = ((hash << 5) + hash) + c; 
    }

    return hash % (unsigned long)table_size;
}

// --- Public API: Table Management ---

struct HashTable* ht_create(int size) {
    if (size <= 0) {
        size = DEFAULT_INITIAL_SIZE;
    }

    struct HashTable* table = malloc(sizeof(struct HashTable));
    if (!table) {
        perror("ht_create: malloc failed for table");
        return NULL;
    }

    table->size = size;
    table->count = 0;
    
    // calloc zeroes the memory, so all bucket pointers are initially NULL
    table->buckets = calloc(table->size, sizeof(struct HashNode*));
    if (!table->buckets) {
        perror("ht_create: calloc failed for buckets");
        free(table);
        return NULL;
    }

    return table;
}

/**
 * @brief Helper to free a single permissions list.
 */
static void free_permissions_list(struct PermissionEntry* head) {
    while (head != NULL) {
        struct PermissionEntry* temp = head;
        head = head->next;
        free(temp->username);
        free(temp);
    }
}

void ht_free(struct HashTable* table) {
    if (!table) return;

    for (int i = 0; i < table->size; ++i) {
        struct HashNode* node = table->buckets[i];
        while (node != NULL) {
            struct HashNode* temp = node;
            node = node->next;

            // Free all memory owned by the node
            free(temp->key);
            
            // IMPORTANT: Free the user-managed string if it's set
            if (temp->value.storage_server_ip) {
                free(temp->value.storage_server_ip);
            }

            // Free the inner permissions list
            free_permissions_list(temp->value.permissions_head);

            // Free the node itself
            free(temp);
        }
    }

    free(table->buckets);
    free(table);
}

// --- Public API: Core Operations ---

/**
 * @brief Internal resizing function.
 * Creates a new, larger bucket array and re-hashes all existing entries.
 */
static void ht_resize(struct HashTable* table, int new_size) {
    if (new_size <= table->size) return; // Should only grow

    struct HashNode** new_buckets = calloc(new_size, sizeof(struct HashNode*));
    if (!new_buckets) {
        perror("ht_resize: calloc failed");
        // Not fatal, we can continue with the old size
        return; 
    }

    // Re-hash all existing nodes
    for (int i = 0; i < table->size; ++i) {
        struct HashNode* node = table->buckets[i];
        while (node != NULL) {
            struct HashNode* next_node = node->next; // Save next
            
            // Find new bucket
            unsigned long new_index = hash_function(node->key, new_size);
            
            // Insert at the head of the new bucket's list
            node->next = new_buckets[new_index];
            new_buckets[new_index] = node;

            node = next_node;
        }
    }

    // Free the old array and update the table
    free(table->buckets);
    table->buckets = new_buckets;
    table->size = new_size;
}

struct FileMetadata* ht_get(struct HashTable* table, const char* key) {
    if (!table || !key) return NULL;

    unsigned long index = hash_function(key, table->size);
    struct HashNode* node = table->buckets[index];

    // Walk the chain
    while (node != NULL) {
        if (strcmp(node->key, key) == 0) {
            return &(node->value); // Found
        }
        node = node->next;
    }

    return NULL; // Not found
}

struct FileMetadata* ht_insert(struct HashTable* table, const char* key) {
    if (!table || !key) return NULL;

    // Check load factor and resize if necessary
    if ((double)table->count / table->size > LOAD_FACTOR_THRESHOLD) {
        ht_resize(table, table->size * 2);
    }

    unsigned long index = hash_function(key, table->size);
    struct HashNode* node = table->buckets[index];

    // 1. Check if key already exists
    while (node != NULL) {
        if (strcmp(node->key, key) == 0) {
            // Found existing, just return it
            return &(node->value);
        }
        node = node->next;
    }

    // 2. Key doesn't exist. Create a new node.
    struct HashNode* new_node = malloc(sizeof(struct HashNode));
    if (!new_node) {
        perror("ht_insert: malloc failed for new node");
        return NULL;
    }

    new_node->key = ht_strdup(key);
    if (!new_node->key) {
        free(new_node);
        return NULL;
    }

    // Initialize the metadata to zero/NULL
    memset(&(new_node->value), 0, sizeof(struct FileMetadata));
    new_node->value.time_of_creation = time(NULL);
    new_node->value.last_edit_time = time(NULL);

    // 3. Insert new node at the head of the chain
    new_node->next = table->buckets[index];
    table->buckets[index] = new_node;
    table->count++;

    return &(new_node->value);
}

int ht_delete(struct HashTable* table, const char* key) {
    if (!table || !key) return 0;

    unsigned long index = hash_function(key, table->size);
    struct HashNode* node = table->buckets[index];
    struct HashNode* prev = NULL;

    // Walk the chain
    while (node != NULL) {
        if (strcmp(node->key, key) == 0) {
            // Found it. Unlink from the list.
            if (prev == NULL) {
                // It's the head of the list
                table->buckets[index] = node->next;
            } else {
                // It's in the middle or at the end
                prev->next = node->next;
            }

            // Free all associated memory
            free(node->key);
            if (node->value.storage_server_ip) {
                free(node->value.storage_server_ip);
            }
            free_permissions_list(node->value.permissions_head);
            free(node);

            table->count--;
            return 1; // Success
        }
        prev = node;
        node = node->next;
    }

    return 0; // Not found
}

// --- Public API: Permissions 'g' ---

int permissions_set(struct FileMetadata* meta, const char* username, int permission) {
    if (!meta || !username) return 0;

    struct PermissionEntry* node = meta->permissions_head;
    
    // 1. Check if user already exists
    while (node != NULL) {
        if (strcmp(node->username, username) == 0) {
            node->permission = permission; // Update
            return 1;
        }
        node = node->next;
    }

    // 2. User not found, create new entry
    struct PermissionEntry* new_p = malloc(sizeof(struct PermissionEntry));
    if (!new_p) {
        perror("permissions_set: malloc failed");
        return 0;
    }

    new_p->username = ht_strdup(username);
    if (!new_p->username) {
        free(new_p);
        return 0;
    }
    
    new_p->permission = permission;

    // 3. Add to head of the list
    new_p->next = meta->permissions_head;
    meta->permissions_head = new_p;

    return 1;
}

int permissions_get(struct FileMetadata* meta, const char* username) {
    if (!meta || !username) return 0; // Default to no access

    struct PermissionEntry* node = meta->permissions_head;

    while (node != NULL) {
        if (strcmp(node->username, username) == 0) {
            return node->permission; // Found
        }
        node = node->next;
    }

    return 0; // Not found, default to no access
}

int permissions_remove(struct FileMetadata* meta, const char* username) {
    if (!meta || !username) return 0;
    struct PermissionEntry* prev = NULL;
    struct PermissionEntry* node = meta->permissions_head;
    while (node != NULL) {
        if (strcmp(node->username, username) == 0) {
            if (prev) prev->next = node->next; else meta->permissions_head = node->next;
            free(node->username);
            free(node);
            return 1;
        }
        prev = node;
        node = node->next;
    }
    return 0;
}