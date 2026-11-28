#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <wchar.h>

/**
 * Centralized allocation helpers.
 *
 * These are deliberately simple and brutal: on allocation failure we
 * print a message and terminate. This is intentional for an interactive
 * editor — we would rather crash loudly than silently corrupt state or
 * lose the user's work.
 */

/* Memory kept back so that, when an allocation fails, the failure
 * handler still has room to save the user's work and restore the
 * terminal before led exits. */
static void *g_reserve;
static void (*g_on_failure) (void);

void
xalloc_reserve (size_t n)
{
  free (g_reserve);
  g_reserve = n ? malloc (n) : NULL;
}

void
xalloc_on_failure (void (*fn) (void))
{
  g_on_failure = fn;
}

static void
out_of_memory (const char *who)
{
  static int failing;
  free (g_reserve);
  g_reserve = NULL;
  /* The handler may allocate; if that fails too, do not go round again. */
  if (!failing && g_on_failure)
    {
      failing = 1;
      g_on_failure ();
    }
  fprintf (stderr, "led: out of memory (%s)\n", who);
  exit (EXIT_FAILURE);
}

void* xmalloc(size_t n)
{
    void *p = malloc(n);
    if (!p)
        out_of_memory ("xmalloc");
    return p;
}

void* xrealloc(void *p, size_t n)
{
    void *np = realloc(p, n);
    if (!np)
        out_of_memory ("xrealloc");
    return np;
}

void* xcalloc(size_t nmemb, size_t size)
{
    void *p = calloc(nmemb, size);
    if (!p)
        out_of_memory ("xcalloc");
    return p;
}

bool
is_filename_safe (const char *fn)
{
  if (!fn || !*fn)
    return false;
  /* A whole path, not one name: the limit is the system's, less room
   * for the suffixes led adds beside it (.recovery, .bak.N, .ledtmp.PID). */
  size_t n = strlen (fn);
  if (n > LED_PATH_LIMIT)
    return false;
  for (size_t i = 0; i < n; i++)
    {
      unsigned char c = (unsigned char) fn[i];
      if (c < 32 || c == 127)
        return false;
    }
  return true;
}

int
utf8_char_len (const char *s, int maxlen)
{
  if (!s || maxlen <= 0)
    return 0;
  unsigned char c = (unsigned char) s[0];
  int need;
  if (c < 0x80)
    need = 1;
  else if ((c & 0xE0) == 0xC0)
    need = 2;
  else if ((c & 0xF0) == 0xE0)
    need = 3;
  else if ((c & 0xF8) == 0xF0)
    need = 4;
  else
    return 1;
  if (need > maxlen)
    return 1;
  for (int i = 1; i < need; i++)
    {
      if (((unsigned char) s[i] & 0xC0) != 0x80)
        return 1;
    }
  return need;
}

int
utf8_char_width (const char *s, int maxlen)
{
  if (!s || maxlen <= 0)
    return 0;
  if ((unsigned char) s[0] == '\t')
    return 1;
  int clen = utf8_char_len (s, maxlen);
  wchar_t wc;
  mbstate_t st;
  memset (&st, 0, sizeof st);
  size_t n = mbrtowc (&wc, s, (size_t) clen, &st);
  if (n == (size_t) -1 || n == (size_t) -2 || n == 0)
    return 1;
  int w = wcwidth (wc);
  return (w < 0) ? 1 : w;
}

int
utf8_visual_width (const char *s, int byte_len, int tab_width, int start_vis)
{
  int vis = start_vis;
  int i = 0;
  if (tab_width <= 0)
    tab_width = 8;
  while (i < byte_len)
    {
      if (s[i] == '\t')
        {
          vis += tab_width - (vis % tab_width);
          i++;
        }
      else
        {
          int clen = utf8_char_len (s + i, byte_len - i);
          vis += utf8_char_width (s + i, byte_len - i);
          i += clen;
        }
    }
  return vis - start_vis;
}

int
utf8_fit_bytes (const char *s, int byte_len, int max_vis, int tab_width,
                int start_vis)
{
  if (!s || byte_len <= 0 || max_vis <= 0)
    return 0;
  if (tab_width <= 0)
    tab_width = 8;
  int vis = 0;
  int i = 0;
  int col = start_vis;
  while (i < byte_len)
    {
      int clen;
      int cw;
      if (s[i] == '\t')
        {
          clen = 1;
          cw = tab_width - (col % tab_width);
        }
      else
        {
          clen = utf8_char_len (s + i, byte_len - i);
          cw = utf8_char_width (s + i, byte_len - i);
        }
      if (vis + cw > max_vis)
        break;
      vis += cw;
      col += cw;
      i += clen;
    }
  return i;
}

/* === Shell here-documents === */

static unsigned long
heredoc_hash (const char *s, int n)
{
  unsigned long h = 2166136261UL;
  for (int i = 0; i < n; i++)
    h = (h ^ (unsigned char) s[i]) * 16777619UL;
  return h & 0xFFFFFFUL;
}

int
heredoc_open (const char *s, int len, int i, int *end)
{
  if (i + 2 > len || s[i] != '<' || s[i + 1] != '<')
    return 0;
  if (i + 2 < len && s[i + 2] == '<')
    return 0;                   /* <<< is a here-string */
  if (i > 0 && s[i - 1] == '<')
    return 0;
  /* Inside $(( )) or (( )), << is a shift. */
  int depth = 0;
  for (int k = 0; k + 1 < i; k++)
    {
      if (s[k] == '(' && s[k + 1] == '(')
        {
          depth++;
          k++;
        }
      else if (s[k] == ')' && s[k + 1] == ')')
        {
          if (depth > 0)
            depth--;
          k++;
        }
    }
  if (depth > 0)
    return 0;
  int j = i + 2;
  int tabs = 0;
  if (j < len && s[j] == '-')
    {
      tabs = 1;
      j++;
    }
  while (j < len && (s[j] == ' ' || s[j] == '\t'))
    j++;
  int ws, we;
  if (j < len && (s[j] == '\'' || s[j] == '"'))
    {
      char q = s[j++];
      ws = j;
      while (j < len && s[j] != q)
        j++;
      we = j;
      if (j < len)
        j++;
    }
  else
    {
      if (j < len && s[j] == '\\')
        j++;                    /* \EOF quotes the word too */
      ws = j;
      while (j < len && !strchr (" \t;&|<>()", s[j]))
        j++;
      we = j;
    }
  if (we <= ws)
    return 0;
  *end = j;
  return LED_OPEN_HEREDOC | (tabs ? LED_HEREDOC_TABS : 0)
    | (int) heredoc_hash (s + ws, we - ws);
}

int
heredoc_closes (const char *line, int len, int state)
{
  int k = 0;
  if (state & LED_HEREDOC_TABS)
    while (k < len && line[k] == '\t')
      k++;
  return (int) heredoc_hash (line + k, len - k) == (state & 0xFFFFFF);
}
