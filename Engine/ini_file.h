#ifndef FORKEDJTX_INI_FILE_H_
#define FORKEDJTX_INI_FILE_H_

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  char * section;
  char * key;
  char * value;
} ini_entry_t;

typedef struct {
  ini_entry_t * entries;
  size_t count;
  size_t cap;
  char path[512];
} ini_file_t;

void ini_init(ini_file_t * ini);
void ini_free(ini_file_t * ini);
bool ini_load(ini_file_t * ini, char const * path);
bool ini_save(ini_file_t const * ini, char const * path_override);

char const * ini_get_str(ini_file_t const * ini, char const * section, char const * key, char const * def);
int ini_get_int(ini_file_t const * ini, char const * section, char const * key, int def);
double ini_get_double(ini_file_t const * ini, char const * section, char const * key, double def);
bool ini_get_bool(ini_file_t const * ini, char const * section, char const * key, bool def);

void ini_set_str(ini_file_t * ini, char const * section, char const * key, char const * val);
void ini_set_int(ini_file_t * ini, char const * section, char const * key, int val);
void ini_set_double(ini_file_t * ini, char const * section, char const * key, double val);
void ini_set_bool(ini_file_t * ini, char const * section, char const * key, bool val);

char * str_trim_inplace(char * s);

#endif
