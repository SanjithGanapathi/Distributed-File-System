#ifndef SS_TEXT_H
#define SS_TEXT_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    char **words;
    int count;
    char delim;
} SSSentence;

typedef struct {
    SSSentence *sentences;
    int count;
} SSTextDoc;

int ss_text_load(const char *root, const char *filename, SSTextDoc *doc);
int ss_text_apply(SSTextDoc *doc, int sentence_no, int word_index, const char *content);
int ss_text_apply_n(SSTextDoc *doc, int sentence_no, int word_index, const char *content, size_t len);
int ss_text_commit(SSTextDoc *doc, const char *root, const char *filename);
void ss_text_free(SSTextDoc *doc);

int ss_sentence_to_string(const SSSentence *sentence, char **out, size_t *out_len);
int ss_text_to_string(SSTextDoc *doc, char **out, size_t *out_len);
void ss_text_trim_trailing_empty(SSTextDoc *doc);

int ss_text_read_file(const char *root, const char *filename, char **out, size_t *out_len);
int ss_text_write_file_atomic(const char *root, const char *filename, const char *data, size_t len);

#endif
