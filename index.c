// index.c — Staging area implementation
//
// Text format of .pes/index (one entry per line, sorted by path):
//
//   <mode-octal> <64-char-hex-hash> <mtime-seconds> <size> <path>
//
// Example:
//   100644 a1b2c3d4e5f6...  1699900000 42 README.md
//   100644 f7e8d9c0b1a2...  1699900100 128 src/main.c
//
// This is intentionally a simple text format. No magic numbers, no
// binary parsing. The focus is on the staging area CONCEPT (tracking
// what will go into the next commit) and ATOMIC WRITES (temp+rename).
//
// PROVIDED functions: index_find, index_remove, index_status
// TODO functions:     index_load, index_save, index_add

#include "index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>

// ─── PROVIDED ────────────────────────────────────────────────────────────────

// Find an index entry by path (linear scan).
IndexEntry* index_find(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0)
            return &index->entries[i];
    }
    return NULL;
}

// Remove a file from the index.
// Returns 0 on success, -1 if path not in index.
int index_remove(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0) {
            int remaining = index->count - i - 1;
            if (remaining > 0)
                memmove(&index->entries[i], &index->entries[i + 1],
                        remaining * sizeof(IndexEntry));
            index->count--;
            return index_save(index);
        }
    }
    fprintf(stderr, "error: '%s' is not in the index\n", path);
    return -1;
}

// Print the status of the working directory.
//
// Identifies files that are staged, unstaged (modified/deleted in working dir),
// and untracked (present in working dir but not in index).
// Returns 0.
int index_status(const Index *index) {
    printf("Staged changes:\n");
    int staged_count = 0;
    // Note: A true Git implementation deeply diffs against the HEAD tree here.
    // For this lab, displaying indexed files represents the staging intent.
    for (int i = 0; i < index->count; i++) {
        printf("  staged:     %s\n", index->entries[i].path);
        staged_count++;
    }
    if (staged_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    printf("Unstaged changes:\n");
    int unstaged_count = 0;
    for (int i = 0; i < index->count; i++) {
        struct stat st;
        if (stat(index->entries[i].path, &st) != 0) {
            printf("  deleted:    %s\n", index->entries[i].path);
            unstaged_count++;
        } else {
            // Fast diff: check metadata instead of re-hashing file content
            if (st.st_mtime != (time_t)index->entries[i].mtime_sec || st.st_size != (off_t)index->entries[i].size) {
                printf("  modified:   %s\n", index->entries[i].path);
                unstaged_count++;
            }
        }
    }
    if (unstaged_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    printf("Untracked files:\n");
    int untracked_count = 0;
    DIR *dir = opendir(".");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            // Skip hidden directories, parent directories, and build artifacts
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            if (strcmp(ent->d_name, ".pes") == 0) continue;
            if (strcmp(ent->d_name, "pes") == 0) continue; // compiled executable
            if (strstr(ent->d_name, ".o") != NULL) continue; // object files

            // Check if file is tracked in the index
            int is_tracked = 0;
            for (int i = 0; i < index->count; i++) {
                if (strcmp(index->entries[i].path, ent->d_name) == 0) {
                    is_tracked = 1;
                    break;
                }
            }

            if (!is_tracked) {
                struct stat st;
                stat(ent->d_name, &st);
                if (S_ISREG(st.st_mode)) { // Only list regular files for simplicity
                    printf("  untracked:  %s\n", ent->d_name);
                    untracked_count++;
                }
            }
        }
        closedir(dir);
    }
    if (untracked_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    return 0;
}

// ─── TODO: Implement these ───────────────────────────────────────────────────

static int compare_index_entries(const void *a, const void *b) {
    const IndexEntry *ea = (const IndexEntry *)a;
    const IndexEntry *eb = (const IndexEntry *)b;
    return strcmp(ea->path, eb->path);
}

// Load the index from .pes/index.
int index_load(Index *index) {
    if (!index) return -1;

    index->count = 0;

    FILE *fp = fopen(INDEX_FILE, "r");
    if (!fp) {
        // Missing index file means empty index, not an error
        return 0;
    }

    while (index->count < MAX_INDEX_ENTRIES) {
        IndexEntry entry;
        char hex[HASH_HEX_SIZE + 1];

        int rc = fscanf(fp, "%o %64s %ld %zu %4095[^\n]\n",
                        &entry.mode,
                        hex,
                        &entry.mtime_sec,
                        &entry.size,
                        entry.path);

        if (rc == EOF) break;
        if (rc != 5) {
            fclose(fp);
            return -1;
        }

        if (hex_to_hash(hex, &entry.id) != 0) {
            fclose(fp);
            return -1;
        }

        index->entries[index->count++] = entry;
    }

    fclose(fp);
    return 0;
}

// Save the index to .pes/index atomically.
int index_save(const Index *index) {
    if (!index) return -1;

    Index tmp = *index;
    qsort(tmp.entries, tmp.count, sizeof(IndexEntry), compare_index_entries);

    char tmp_path[512];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", INDEX_FILE);

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) return -1;

    for (int i = 0; i < tmp.count; i++) {
        char hex[HASH_HEX_SIZE + 1];
        hash_to_hex(&tmp.entries[i].id, hex);

        fprintf(fp, "%06o %s %ld %zu %s\n",
                tmp.entries[i].mode,
                hex,
                (long)tmp.entries[i].mtime_sec,
                tmp.entries[i].size,
                tmp.entries[i].path);
    }

    fflush(fp);
    if (fsync(fileno(fp)) != 0) {
        fclose(fp);
        unlink(tmp_path);
        return -1;
    }

    if (fclose(fp) != 0) {
        unlink(tmp_path);
        return -1;
    }

    if (rename(tmp_path, INDEX_FILE) != 0) {
        unlink(tmp_path);
        return -1;
    }

    return 0;
}

// Stage a file for the next commit.
int index_add(Index *index, const char *path) {
    if (!index || !path) return -1;

    struct stat st;
    if (stat(path, &st) != 0) {
        perror("stat");
        return -1;
    }

    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "error: '%s' is not a regular file\n", path);
        return -1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        perror("fopen");
        return -1;
    }

    void *data = NULL;
    if (st.st_size > 0) {
        data = malloc((size_t)st.st_size);
        if (!data) {
            fclose(fp);
            return -1;
        }

        size_t nread = fread(data, 1, (size_t)st.st_size, fp);
        if (nread != (size_t)st.st_size) {
            free(data);
            fclose(fp);
            return -1;
        }
    }

    fclose(fp);

    ObjectID id;
    if (object_write(OBJ_BLOB, data ? data : "", (size_t)st.st_size, &id) != 0) {
        free(data);
        return -1;
    }

    free(data);

    IndexEntry *existing = index_find(index, path);
    if (existing) {
        existing->id = id;
        existing->mtime_sec = st.st_mtime;
        existing->size = (size_t)st.st_size;
        existing->mode = (st.st_mode & S_IXUSR) ? 100755 : 100644;
    } else {
        if (index->count >= MAX_INDEX_ENTRIES) {
            fprintf(stderr, "error: index is full\n");
            return -1;
        }

        IndexEntry *e = &index->entries[index->count++];
        e->id = id;
        e->mtime_sec = st.st_mtime;
        e->size = (size_t)st.st_size;
        e->mode = (st.st_mode & S_IXUSR) ? 100755 : 100644;
        strncpy(e->path, path, sizeof(e->path) - 1);
        e->path[sizeof(e->path) - 1] = '\0';
    }

    return index_save(index);
}