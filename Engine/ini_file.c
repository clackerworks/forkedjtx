#include "Engine/ini_file.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char * str_trim_inplace(char * s)
{
  if (!s) return s;
  while (*s && isspace((unsigned char)*s)) ++s;
  size_t n = strlen(s);
  while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
  return s;
}

static char * xstrdup(char const * s)
{
  size_t n = strlen(s ? s : "");
  char * p = (char *)malloc(n + 1);
  if (p) memcpy(p, s ? s : "", n + 1);
  return p;
}

void ini_init(ini_file_t * ini)
{
  memset(ini, 0, sizeof(*ini));
}

void ini_free(ini_file_t * ini)
{
  for (size_t i = 0; i < ini->count; ++i) {
    free(ini->entries[i].section);
    free(ini->entries[i].key);
    free(ini->entries[i].value);
  }
  free(ini->entries);
  ini->entries = NULL;
  ini->count = 0;
  ini->cap = 0;
}

static ini_entry_t * find_entry(ini_file_t const * ini, char const * sec, char const * key)
{
  for (size_t i = 0; i < ini->count; ++i) {
    if (strcmp(ini->entries[i].section, sec) == 0 && strcmp(ini->entries[i].key, key) == 0) {
      return &ini->entries[i];
    }
  }
  return NULL;
}

void ini_set_str(ini_file_t * ini, char const * section, char const * key, char const * val)
{
  char const * sec = section ? section : "";
  if (!key || !*key) return;
  ini_entry_t * e = find_entry(ini, sec, key);
  if (e) {
    free(e->value);
    e->value = xstrdup(val);
    return;
  }
  if (ini->count == ini->cap) {
    size_t ncap = ini->cap ? ini->cap * 2 : 64;
    ini_entry_t * ne = (ini_entry_t *)realloc(ini->entries, ncap * sizeof(ini_entry_t));
    if (!ne) return;
    ini->entries = ne;
    ini->cap = ncap;
  }
  ini->entries[ini->count].section = xstrdup(sec);
  ini->entries[ini->count].key = xstrdup(key);
  ini->entries[ini->count].value = xstrdup(val);
  ++ini->count;
}

void ini_set_int(ini_file_t * ini, char const * section, char const * key, int val)
{
  char buf[32];
  snprintf(buf, sizeof(buf), "%d", val);
  ini_set_str(ini, section, key, buf);
}

void ini_set_double(ini_file_t * ini, char const * section, char const * key, double val)
{
  char buf[48];
  snprintf(buf, sizeof(buf), "%g", val);
  ini_set_str(ini, section, key, buf);
}

void ini_set_bool(ini_file_t * ini, char const * section, char const * key, bool val)
{
  ini_set_str(ini, section, key, val ? "true" : "false");
}

bool ini_load(ini_file_t * ini, char const * path)
{
  ini_free(ini);
  snprintf(ini->path, sizeof(ini->path), "%s", path ? path : "");
  FILE * f = fopen(ini->path, "r");
  if (!f) return false;

  char sec[128] = "";
  char line[4096];
  while (fgets(line, sizeof(line), f)) {
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    char * t = str_trim_inplace(line);
    if (!*t || *t == ';' || *t == '#') continue;

    size_t tn = strlen(t);
    if (t[0] == '[' && tn >= 2 && t[tn - 1] == ']') {
      t[tn - 1] = '\0';
      char * sn = str_trim_inplace(t + 1);
      snprintf(sec, sizeof(sec), "%s", sn);
      continue;
    }

    char * eq = strchr(t, '=');
    if (!eq) continue;
    *eq = '\0';
    char * k = str_trim_inplace(t);
    char * v = str_trim_inplace(eq + 1);
    size_t vn = strlen(v);
    if (vn >= 2 && v[0] == '"' && v[vn - 1] == '"') {
      v[vn - 1] = '\0';
      ++v;
    }
    if (*k) ini_set_str(ini, sec, k, v);
  }
  fclose(f);
  return true;
}

bool ini_save(ini_file_t const * ini, char const * path_override)
{
  char const * target = (path_override && *path_override) ? path_override : ini->path;
  if (!target || !*target) return false;
  FILE * f = fopen(target, "w");
  if (!f) return false;

  /* Emit grouped by distinct section in order of first appearance */
  bool * emitted = (bool *)calloc(ini->count ? ini->count : 1, sizeof(bool));
  if (!emitted) { fclose(f); return false; }

  bool first_sec = true;
  for (size_t i = 0; i < ini->count; ++i) {
    if (emitted[i]) continue;
    char const * sec = ini->entries[i].section;
    if (!first_sec) fputc('\n', f);
    first_sec = false;
    if (*sec) fprintf(f, "[%s]\n", sec);
    for (size_t j = i; j < ini->count; ++j) {
      if (!emitted[j] && strcmp(ini->entries[j].section, sec) == 0) {
        emitted[j] = true;
        char const * v = ini->entries[j].value;
        bool need_q = (strncmp(v, "@Variant(", 9) != 0) && (strchr(v, ',') || strchr(v, ':'));
        if (need_q) fprintf(f, "%s=\"%s\"\n", ini->entries[j].key, v);
        else        fprintf(f, "%s=%s\n", ini->entries[j].key, v);
      }
    }
  }
  free(emitted);
  bool ok = ferror(f) == 0;
  fclose(f);
  return ok;
}

char const * ini_get_str(ini_file_t const * ini, char const * section, char const * key, char const * def)
{
  ini_entry_t * e = find_entry(ini, section ? section : "", key ? key : "");
  return e ? e->value : (def ? def : "");
}

int ini_get_int(ini_file_t const * ini, char const * section, char const * key, int def)
{
  char const * s = ini_get_str(ini, section, key, "");
  if (!*s) return def;
  char * endp = NULL;
  long v = strtol(s, &endp, 10);
  return (endp && endp != s) ? (int)v : def;
}

double ini_get_double(ini_file_t const * ini, char const * section, char const * key, double def)
{
  char const * s = ini_get_str(ini, section, key, "");
  if (!*s) return def;
  char * endp = NULL;
  double v = strtod(s, &endp);
  return (endp && endp != s) ? v : def;
}

bool ini_get_bool(ini_file_t const * ini, char const * section, char const * key, bool def)
{
  char const * s = ini_get_str(ini, section, key, "");
  if (!*s) return def;
  if (strcasecmp(s, "true") == 0 || strcmp(s, "1") == 0 ||
      strcasecmp(s, "yes") == 0 || strcasecmp(s, "on") == 0) return true;
  if (strcasecmp(s, "false") == 0 || strcmp(s, "0") == 0 ||
      strcasecmp(s, "no") == 0 || strcasecmp(s, "off") == 0) return false;
  return def;
}

void ini_decode_variant_lower(char const * raw, char * dst, size_t dst_sz)
{
  if (!dst || dst_sz == 0) return;
  size_t out = 0;
  if (!raw) { dst[0] = '\0'; return; }
  if (strncmp(raw, "@Variant(", 9) != 0) {
    for (size_t i = 0; raw[i] && out + 1 < dst_sz; ++i) {
      dst[out++] = (char)tolower((unsigned char)raw[i]);
    }
    dst[out] = '\0';
    return;
  }
  for (size_t i = 9; raw[i] && out + 1 < dst_sz; ++i) {
    if (raw[i] == '\\' && raw[i + 1]) {
      if (raw[i + 1] == 'x' && raw[i + 2]) {
        unsigned int val = 0;
        size_t j = i + 2;
        int d = 0;
        while (raw[j] && d < 2 && isxdigit((unsigned char)raw[j])) {
          val <<= 4;
          char h = raw[j++];
          if (h >= '0' && h <= '9') val |= (unsigned int)(h - '0');
          else if (h >= 'a' && h <= 'f') val |= (unsigned int)(h - 'a' + 10);
          else val |= (unsigned int)(h - 'A' + 10);
          ++d;
        }
        dst[out++] = (val >= 0x20 && val < 0x7f) ? (char)tolower((int)val) : ' ';
        i = j - 1;
      } else if (raw[i + 1] == '0') {
        dst[out++] = ' ';
        ++i;
      } else {
        dst[out++] = (char)tolower((unsigned char)raw[++i]);
      }
    } else {
      dst[out++] = (char)tolower((unsigned char)raw[i]);
    }
  }
  dst[out] = '\0';
}
