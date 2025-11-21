#define _POSIX_C_SOURCE 200112L
#include "ss_text.h"
#include "log_common.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

static size_t ss_strnlen(const char *s, size_t maxlen) {
    if (!s) return 0;
    size_t len = 0;
    while (len < maxlen && s[len] != '\0') {
        len++;
    }
    return len;
}

static int read_all_file(const char *path, char **out, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    size_t n = (size_t)st.st_size;
    char *buf = (char*)malloc(n + 1);
    if (!buf) { close(fd); return -1; }
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r < 0) { free(buf); close(fd); return -1; }
        if (r == 0) break;
        off += (size_t)r;
    }
    buf[off] = '\0';
    close(fd);
    *out = buf;
    if (out_len) *out_len = off;
    return 0;
}

static int write_all_file_tmp_commit(const char *path, const char *data, size_t len) {
    char tmp[1024];
    size_t lp = strlen(path);
    if (lp + 5 >= sizeof(tmp)) return -1;
    memcpy(tmp, path, lp);
    memcpy(tmp + lp, ".tmp", 5);
    int fd = open(tmp, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    fsync(fd);
    close(fd);
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

static void free_sentence(SSSentence *s) {
    if (!s) return;
    for (int i = 0; i < s->count; ++i) free(s->words[i]);
    free(s->words);
    s->words = NULL; s->count = 0; s->delim = 0;
}

static void add_sentence(SSTextDoc *doc, SSSentence *s) {
    int n = doc->count;
    SSSentence *ns = (SSSentence*)realloc(doc->sentences, (n + 1) * sizeof(SSSentence));
    if (!ns) return;
    doc->sentences = ns;
    doc->sentences[n] = *s;
    doc->count = n + 1;
}

static int is_single_punct_word(const char *w) {
    return (w && w[0] != '\0' && w[1] == '\0' && (w[0] == '.' || w[0] == '!' || w[0] == '?'));
}

static void split_words(const char *str, SSSentence *out) {
    out->words = NULL; out->count = 0;
    const char *p = str;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        size_t L = (size_t)(p - start);
        char *w = (char*)malloc(L + 1);
        if (!w) return;
        memcpy(w, start, L); w[L] = '\0';
        char **nw = (char**)realloc(out->words, (out->count + 1) * sizeof(char*));
        if (!nw) { free(w); return; }
        out->words = nw; out->words[out->count++] = w;
    }
}

void ss_text_trim_trailing_empty(SSTextDoc *doc) {
    if (!doc || doc->count <= 0) return;
    while (doc->count > 0) {
        SSSentence *last = &doc->sentences[doc->count - 1];
        if (last->count == 0 && last->delim == 0) {
            free_sentence(last);
            doc->count -= 1;
        } else {
            break;
        }
    }
}

static void segment_sentences(const char *text, SSTextDoc *doc) {
    doc->sentences = NULL; doc->count = 0;
    const char *p = text; const char *seg_start = text;
    while (*p) {
        char c = *p;
        if (c == '.' || c == '!' || c == '?') {
            size_t L = (size_t)(p - seg_start);
            char *seg = (char*)malloc(L + 1);
            if (!seg) return;
            memcpy(seg, seg_start, L); seg[L] = '\0';
            SSSentence s = (SSSentence){0};
            s.delim = c;
            split_words(seg, &s);
            add_sentence(doc, &s);
            free(seg);
            p++; seg_start = p;
            continue;
        }
        p++;
    }
    if (seg_start != p) {
        size_t L = (size_t)(p - seg_start);
        char *seg = (char*)malloc(L + 1);
        if (!seg) return;
        memcpy(seg, seg_start, L); seg[L] = '\0';
        SSSentence s = (SSSentence){0};
        s.delim = 0;
        split_words(seg, &s);
        add_sentence(doc, &s);
        free(seg);
    }
    if (doc->count == 0) {
        SSSentence s = (SSSentence){0};
        s.delim = 0;
        add_sentence(doc, &s);
    }
}

int ss_text_load(const char *root, const char *filename, SSTextDoc *doc) {
    if (!root || !filename || !doc) return -1;
    char path[1024];
    size_t lr = strlen(root), lf = strlen(filename);
    if (lr + 1 + lf + 1 >= sizeof(path)) return -1;
    memcpy(path, root, lr); path[lr] = '/'; memcpy(path + lr + 1, filename, lf + 1);
    char *data = NULL; size_t n = 0;
    if (read_all_file(path, &data, &n) != 0) return -2;
    segment_sentences(data, doc);
    free(data);
    return 0;
}

int ss_text_apply(SSTextDoc *doc, int sentence_no, int word_index, const char *content) {
    if (!doc || sentence_no < 0 || sentence_no >= doc->count || word_index < 0 || !content) return -1;
    SSSentence *s = &doc->sentences[sentence_no];
    {
        char d0[160]; snprintf(d0, sizeof(d0), "apply pre: sent=%d count=%d words_ptr=%p idx=%d", sentence_no, s->count, (void*)s->words, word_index);
        log_info("APPLY_PRE", d0);
    }
    {
        char dC[160]; snprintf(dC, sizeof(dC), "content ptr=%p", (void*)content);
        log_info("APPLY_CONTENT_PTR", dC);
    }
    size_t Ld = ss_strnlen(content, 1048576);
    if (Ld >= 1048576) { log_error("APPLY_CONTENT_ERR", "content missing NUL or too long"); return -1; }
    char *dup = (char*)malloc(Ld + 1);
    if (!dup) { log_error("APPLY_MALLOC_FAIL", "dup alloc failed"); return -1; }
    memcpy(dup, content, Ld);
    dup[Ld] = '\0';
    {
        char dS[160]; snprintf(dS, sizeof(dS), "dup ok ptr=%p len=%zu", (void*)dup, Ld);
        log_info("APPLY_DUP_OK", dS);
    }
    if (word_index > s->count) { free(dup); return -2; }
    // tokenize dup by whitespace
    size_t tcount = 0; char *p = dup;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        tcount++;
        while (*p && !isspace((unsigned char)*p)) p++;
    }
    if (tcount == 0) { free(dup); return 0; }
    char **parts = (char**)malloc(tcount * sizeof(char*));
    if (!parts) { free(dup); return -1; }
    p = dup; size_t k = 0;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) { *p = '\0'; p++; }
        parts[k++] = start;
    }
    // duplicate tokens to stable allocations
    char **inserts = (char**)malloc(tcount * sizeof(char*));
    if (!inserts) { free(parts); free(dup); return -1; }
    for (size_t i = 0; i < tcount; ++i) {
        size_t L = ss_strnlen(parts[i], 1048576);
        char *w = (char*)malloc(L + 1);
        if (!w) { for (size_t j = 0; j < i; ++j) free(inserts[j]); free(inserts); free(parts); free(dup); return -1; }
        memcpy(w, parts[i], L); w[L] = '\0';
        inserts[i] = w;
    }
    {
        char dR0[180]; snprintf(dR0, sizeof(dR0), "realloc in: old_ptr=%p old_count=%d new_count=%d", (void*)s->words, s->count, s->count + (int)tcount);
        log_info("APPLY_REALLOC_IN", dR0);
    }
    char **nw = (char**)realloc(s->words, (s->count + (int)tcount) * sizeof(char*));
    if (!nw) { for (size_t j = 0; j < tcount; ++j) free(inserts[j]); free(inserts); free(parts); free(dup); return -1; }
    s->words = nw;
    {
        char dR1[180]; snprintf(dR1, sizeof(dR1), "realloc ok: new_ptr=%p", (void*)s->words);
        log_info("APPLY_REALLOC_OK", dR1);
    }
    if (s->count - word_index > 0) {
        memmove(&s->words[word_index + tcount], &s->words[word_index], (size_t)(s->count - word_index) * sizeof(char*));
    }
    for (size_t i = 0; i < tcount; ++i) s->words[word_index + (int)i] = inserts[i];
    s->count += (int)tcount;
    {
        char d2[192]; snprintf(d2, sizeof(d2), "apply insert_many: sent=%d added=%zu new_count=%d ins_idx=%d", sentence_no, tcount, s->count, word_index);
        log_info("APPLY_INSERT_MANY", d2);
    }
    free(inserts); free(parts); free(dup);
    return 0;
}

int ss_text_apply_n(SSTextDoc *doc, int sentence_no, int word_index, const char *content, size_t len) {
    if (!doc || sentence_no < 0 || sentence_no >= doc->count || word_index < 0 || (!content && len > 0)) return -1;
    SSSentence *s = &doc->sentences[sentence_no];
    {
        char d0[192]; snprintf(d0, sizeof(d0), "apply_n pre: sent=%d count=%d words_ptr=%p idx=%d len=%zu", sentence_no, s->count, (void*)s->words, word_index, len);
        log_info("APPLYN_PRE", d0);
    }
    char *dup = (char*)malloc(len + 1);
    if (!dup) { log_error("APPLYN_MALLOC_FAIL", "dup alloc failed"); return -1; }
    if (len > 0 && content) memcpy(dup, content, len);
    dup[len] = '\0';
    {
        char dS[160]; snprintf(dS, sizeof(dS), "dup ok ptr=%p len=%zu", (void*)dup, len);
        log_info("APPLYN_DUP_OK", dS);
    }
    if (word_index > s->count) { free(dup); return -2; }
    // tokenize dup by whitespace
    size_t tcount = 0; char *p = dup;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        tcount++;
        while (*p && !isspace((unsigned char)*p)) p++;
    }
    if (tcount == 0) { free(dup); return 0; }
    char **parts = (char**)malloc(tcount * sizeof(char*));
    if (!parts) { free(dup); return -1; }
    p = dup; size_t k = 0;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) { *p = '\0'; p++; }
        parts[k++] = start;
    }
    // duplicate tokens to stable allocations
    char **inserts = (char**)malloc(tcount * sizeof(char*));
    if (!inserts) { free(parts); free(dup); return -1; }
    for (size_t i = 0; i < tcount; ++i) {
        size_t L = ss_strnlen(parts[i], 1048576);
        char *w = (char*)malloc(L + 1);
        if (!w) { for (size_t j = 0; j < i; ++j) free(inserts[j]); free(inserts); free(parts); free(dup); return -1; }
        memcpy(w, parts[i], L); w[L] = '\0';
        inserts[i] = w;
    }
    {
        char dR0[180]; snprintf(dR0, sizeof(dR0), "realloc in: old_ptr=%p old_count=%d new_count=%d", (void*)s->words, s->count, s->count + (int)tcount);
        log_info("APPLYN_REALLOC_IN", dR0);
    }
    char **nw = (char**)realloc(s->words, (s->count + (int)tcount) * sizeof(char*));
    if (!nw) { for (size_t j = 0; j < tcount; ++j) free(inserts[j]); free(inserts); free(parts); free(dup); return -1; }
    s->words = nw;
    {
        char dR1[180]; snprintf(dR1, sizeof(dR1), "realloc ok: new_ptr=%p", (void*)s->words);
        log_info("APPLYN_REALLOC_OK", dR1);
    }
    if (s->count - word_index > 0) {
        memmove(&s->words[word_index + tcount], &s->words[word_index], (size_t)(s->count - word_index) * sizeof(char*));
    }
    for (size_t i = 0; i < tcount; ++i) s->words[word_index + (int)i] = inserts[i];
    s->count += (int)tcount;
    {
        char d2[192]; snprintf(d2, sizeof(d2), "apply_n insert_many: sent=%d added=%zu new_count=%d ins_idx=%d", sentence_no, tcount, s->count, word_index);
        log_info("APPLYN_INSERT_MANY", d2);
    }
    free(inserts); free(parts); free(dup);
    return 0;
}

static size_t sentence_estimate(const SSSentence *s) {
    size_t L = 0;
    {
        char d[128]; snprintf(d, sizeof(d), "est: count=%d words_ptr=%p delim=%d", s->count, (void*)s->words, (int)s->delim);
        log_info("COMMIT_EST_SENT", d);
    }
    for (int i = 0; i < s->count; ++i) {
        if (!s->words) { log_error("COMMIT_EST_ERR", "words array NULL"); return 0; }
        {
            char d2[128]; snprintf(d2, sizeof(d2), "word[%d] ptr=%p", i, (void*)s->words[i]);
            log_info("COMMIT_EST_WORD", d2);
        }
        if (!s->words[i]) { log_error("COMMIT_EST_ERR", "word ptr NULL"); return 0; }
        size_t len = strlen(s->words[i]);
        L += len;
        if (i + 1 < s->count) L += 1;
    }
    if (s->delim) L += 1;
    {
        char d3[64]; snprintf(d3, sizeof(d3), "est_total=%zu", L);
        log_info("COMMIT_EST_DONE", d3);
    }
    return L;
}

static int validate_doc(const SSTextDoc *doc) {
    if (!doc) return -1;
    for (int i = 0; i < doc->count; ++i) {
        const SSSentence *s = &doc->sentences[i];
        if (s->count < 0) return -1;
        if (s->count == 0) continue;
        if (!s->words) return -1;
        for (int w = 0; w < s->count; ++w) {
            if (!s->words[w]) return -1;
        }
    }
    return 0;
}

int ss_text_commit(SSTextDoc *doc, const char *root, const char *filename) {
    if (!doc || !root || !filename) return -1;
    char d1[128]; snprintf(d1, sizeof(d1), "doc=%p count=%d", (void*)doc, doc->count);
    log_info("COMMIT_START", d1);
    if (validate_doc(doc) != 0) { log_error("COMMIT_VALIDATE_FAIL", "doc validation failed"); return -1; }
    log_info("COMMIT_VALIDATED", "doc validation passed");
    // Build buffer with dynamic growth to avoid pre-estimation
    size_t cap = 256; // initial capacity
    char *buf = (char*)malloc(cap);
    if (!buf) { log_error("COMMIT_MALLOC_FAIL", "malloc failed"); return -1; }
    log_info("COMMIT_BUILD_START", "building output buffer");
    size_t off = 0;
    for (int i = 0; i < doc->count; ++i) {
        SSSentence *s = &doc->sentences[i];
        char d4[128]; snprintf(d4, sizeof(d4), "sentence %d: count=%d", i, s->count);
        log_info("COMMIT_SENTENCE", d4);
        {
            char dptr[160]; snprintf(dptr, sizeof(dptr), "sentence %d: words_ptr=%p delim=%d", i, (void*)s->words, (int)s->delim);
            log_info("COMMIT_SENTENCE_PTR", dptr);
        }
        if (s->count > 0 && s->words == NULL) {
            log_error("COMMIT_SENTENCE_ERR", "words array NULL with count>0");
            free(buf);
            return -1;
        }
        for (int w = 0; w < s->count; ++w) {
            {
                char dwi[160]; snprintf(dwi, sizeof(dwi), "word[%d] base_ptr=%p", w, (void*)s->words);
                log_info("COMMIT_WORD_INDEX", dwi);
            }
            const char *ws = s->words[w];
            {
                char dwp[160]; snprintf(dwp, sizeof(dwp), "word[%d].ptr=%p", w, (void*)ws);
                log_info("COMMIT_WORD_PTR", dwp);
            }
            if (!ws) { log_error("COMMIT_WORD_ERR", "word ptr NULL"); free(buf); return -1; }
            size_t L = ss_strnlen(ws, 1048576);
            if (L >= 1048576) { log_error("COMMIT_WORD_LEN_ERR", "word len >= 1MB or missing NUL"); free(buf); return -1; }
            {
                char dl[160]; snprintf(dl, sizeof(dl), "word[%d].len=%zu off=%zu cap=%zu", w, L, off, cap);
                log_info("COMMIT_WORD_LEN", dl);
            }
            if (off + L + 2 >= cap) {
                size_t newcap = cap * 2;
                if (newcap < off + L + 2) newcap = off + L + 2;
                char *nb = (char*)realloc(buf, newcap);
                if (!nb) { free(buf); return -1; }
                cap = newcap; buf = nb;
                char dg[128]; snprintf(dg, sizeof(dg), "grow cap=%zu", cap);
                log_info("COMMIT_GROW", dg);
            }
            memcpy(buf + off, ws, L); off += L;
            if (w + 1 < s->count) {
                if (off + 1 >= cap) {
                    size_t newcap = cap * 2; if (newcap <= cap) newcap = cap + 16;
                    char *nb = (char*)realloc(buf, newcap);
                    if (!nb) { free(buf); return -1; }
                    cap = newcap; buf = nb;
                }
                buf[off++] = ' ';
            }
        }
        if (s->delim) {
            if (off + 1 >= cap) {
                size_t newcap = cap * 2; if (newcap <= cap) newcap = cap + 16;
                char *nb = (char*)realloc(buf, newcap);
                if (!nb) { free(buf); return -1; }
                cap = newcap; buf = nb;
            }
            buf[off++] = s->delim;
        }
        if (i + 1 < doc->count) {
            if (off + 1 >= cap) {
                size_t newcap = cap * 2; if (newcap <= cap) newcap = cap + 16;
                char *nb = (char*)realloc(buf, newcap);
                if (!nb) { free(buf); return -1; }
                cap = newcap; buf = nb;
            }
            buf[off++] = ' ';
        }
    }
    if (off + 1 >= cap) {
        size_t newcap = cap + 1;
        char *nb = (char*)realloc(buf, newcap);
        if (!nb) { free(buf); return -1; }
        cap = newcap; buf = nb;
    }
    buf[off] = '\0';
    log_info("COMMIT_WRITE_START", "writing to file");

    char path[1024];
    size_t lr = strlen(root), lf = strlen(filename);
    if (lr + 1 + lf + 1 >= sizeof(path)) { free(buf); return -1; }
    memcpy(path, root, lr); path[lr] = '/'; memcpy(path + lr + 1, filename, lf + 1);

    int rc = write_all_file_tmp_commit(path, buf, off);
    free(buf);
    return rc == 0 ? 0 : -1;
}

void ss_text_free(SSTextDoc *doc) {
    if (!doc) return;
    for (int i = 0; i < doc->count; ++i) free_sentence(&doc->sentences[i]);
    free(doc->sentences);
    doc->sentences = NULL; doc->count = 0;
}

int ss_sentence_to_string(const SSSentence *sentence, char **out, size_t *out_len) {
    if (!sentence || !out) return -1;
    size_t total = sentence_estimate(sentence);
    char *buf = (char*)malloc(total + 1);
    if (!buf) return -1;
    size_t off = 0;
    for (int w = 0; w < sentence->count; ++w) {
        if (!sentence->words || !sentence->words[w]) { free(buf); return -1; }
        size_t L = strlen(sentence->words[w]);
        memcpy(buf + off, sentence->words[w], L);
        off += L;
        if (w + 1 < sentence->count) buf[off++] = ' ';
    }
    if (sentence->delim) {
        if (!(off > 0 && buf[off - 1] == sentence->delim)) {
            buf[off++] = sentence->delim;
        }
    }
    buf[off] = '\0';
    if (out_len) *out_len = off;
    *out = buf;
    return 0;
}

int ss_text_to_string(SSTextDoc *doc, char **out, size_t *out_len) {
    if (!doc || !out) return -1;
    if (doc->count <= 0) {
        char *empty = (char*)calloc(1, 1);
        if (!empty) return -1;
        if (out_len) *out_len = 0;
        *out = empty;
        return 0;
    }

    char **segments = (char**)calloc((size_t)doc->count, sizeof(char*));
    size_t *seg_len = (size_t*)calloc((size_t)doc->count, sizeof(size_t));
    if (!segments || !seg_len) {
        free(segments);
        free(seg_len);
        return -1;
    }

    size_t total = 0;
    for (int i = 0; i < doc->count; ++i) {
        if (ss_sentence_to_string(&doc->sentences[i], &segments[i], &seg_len[i]) != 0) {
            for (int j = 0; j <= i; ++j) free(segments[j]);
            free(segments);
            free(seg_len);
            return -1;
        }
        total += seg_len[i];
        if (i + 1 < doc->count) total += 1;
    }

    char *buf = (char*)malloc(total + 1);
    if (!buf) {
        for (int i = 0; i < doc->count; ++i) free(segments[i]);
        free(segments);
        free(seg_len);
        return -1;
    }

    size_t off = 0;
    for (int i = 0; i < doc->count; ++i) {
        if (seg_len[i] > 0) {
            memcpy(buf + off, segments[i], seg_len[i]);
            off += seg_len[i];
        }
        free(segments[i]);
        if (i + 1 < doc->count) buf[off++] = ' ';
    }
    buf[off] = '\0';
    free(segments);
    free(seg_len);
    if (out_len) *out_len = off;
    *out = buf;
    return 0;
}

int ss_text_read_file(const char *root, const char *filename, char **out, size_t *out_len) {
    if (!root || !filename || !out) return -1;
    char path[1024];
    size_t lr = strlen(root), lf = strlen(filename);
    if (lr + 1 + lf + 1 >= sizeof(path)) return -1;
    memcpy(path, root, lr); path[lr] = '/'; memcpy(path + lr + 1, filename, lf + 1);
    return read_all_file(path, out, out_len) == 0 ? 0 : -1;
}

int ss_text_write_file_atomic(const char *root, const char *filename, const char *data, size_t len) {
    if (!root || !filename || !data) return -1;
    char path[1024];
    size_t lr = strlen(root), lf = strlen(filename);
    if (lr + 1 + lf + 1 >= sizeof(path)) return -1;
    memcpy(path, root, lr); path[lr] = '/'; memcpy(path + lr + 1, filename, lf + 1);
    return write_all_file_tmp_commit(path, data, len) == 0 ? 0 : -1;
}
