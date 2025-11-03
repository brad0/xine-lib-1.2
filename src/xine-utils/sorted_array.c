/*
 * Copyright (C) 2000-2025 the xine project
 *
 * This file is part of xine, a free video player.
 *
 * xine is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * xine is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110, USA
 *
 * rewritten by Torsten Jager <t.jager@gmx.de>
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#undef XINE_SARRAY_DEBUG

#include <stdlib.h>
#include <string.h>
#include <xine/attributes.h>
#include <xine/sorted_array.h>
#include <xine/os_types.h>

#ifdef XINE_SARRAY_DEBUG
#  include <stdio.h>
#endif

#define MIN_CHUNK_SIZE 64

/* Array internal struct */
struct xine_sarray_s {
  void                    **chunk;
  size_t                    chunk_size;
  size_t                    size;
  xine_sarray_comparator_t  cmp;
  int                     (*find) (xine_sarray_t *sarray, void *key);
#ifdef XINE_SARRAY_DEBUG
  unsigned int              num_cmp;
#endif
  unsigned int              mode;
  int                       last_add[2];
  unsigned int              first_test;
  unsigned int              same_dir;
  unsigned int              unique_test;
  unsigned int              add_here;
  struct {
    int                    *table;
    xine_sarray_hash_func_t user_get;
    unsigned int            size;
    unsigned int            start;
    unsigned int            stop;
    unsigned int            last_value;
    unsigned int            value;
    int                     dummy_table[2];
  }                         hash;
  void                     *default_chunk[1];
};

static unsigned int _xine_sarray_dummy_hash (void *item) {
  (void)item;
  return 0;
}

static void _xine_sarray_hash_get (xine_sarray_t *sarray, void *item) {
  unsigned int value = sarray->hash.user_get (item);

  if (value > sarray->hash.size - 1)
    value = sarray->hash.size - 1;
  sarray->hash.value = value;
  sarray->hash.start = sarray->hash.table[value];
  sarray->hash.stop = sarray->hash.table[value + 1];
}
  
static void *_xine_sarray_remove (xine_sarray_t *sarray, unsigned int pos) {
  void **here = sarray->chunk + pos, *item = *here;
  unsigned int u = sarray->size - pos - 1;

  while (u--) {
    here[0] = here[1];
    here++;
  }
  sarray->size--;
  sarray->last_add[0] = 0;
  sarray->last_add[1] = 0;
  sarray->same_dir = 0;
  u = sarray->hash.user_get (item) + 1;
  if (u > sarray->hash.size)
    u = sarray->hash.size;
  do {
    sarray->hash.table[u++] -= 1;
  } while (u <= sarray->hash.size);
  return item;
}

static int _xine_sarray_find_default (xine_sarray_t *sarray, void *key) {
  unsigned int a[2] = { sarray->hash.start, sarray->hash.stop }, m = sarray->first_test;

#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp = 0;
#endif
  if (a[0] != a[1]) {
    unsigned int d = sarray->cmp (key, sarray->chunk[m]);
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    if (d == 0)
      return sarray->add_here = m; /* found */
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  while (a[0] + 15 <= a[1]) {
    unsigned int d;
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      return sarray->add_here = m;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      return sarray->add_here = m;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      return sarray->add_here = m;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      return sarray->add_here = m;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  while (a[0] != a[1]) {
    unsigned int d = sarray->cmp (key, sarray->chunk[m]);
#ifdef XINE_SARRAY_DEBUG
    sarray->num_cmp++;
#endif
    if (d == 0)
      return sarray->add_here = m;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  sarray->add_here = m;
  return ~m; /* not found */
}

static int _xine_sarray_find_first (xine_sarray_t *sarray, void *key) {
  unsigned int a[2] = { sarray->hash.start, sarray->hash.stop }, m = sarray->first_test;

  while (a[0] != a[1]) {
    unsigned int d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      break;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  sarray->add_here = m;
  if (a[0] == a[1])
    return ~m;
  a[1] = m;
  m = (a[0] + a[1]) >> 1;
  while (a[0] != a[1]) {
    unsigned int d = -sarray->cmp (key, sarray->chunk[m]);
    d >>= sizeof (d) * 8 - 1;
    a[1 - d] = m + d;
    m = (a[0] + a[1]) >> 1;
  }
  sarray->add_here = a[0];
  return a[0];
}

static int _xine_sarray_find_last (xine_sarray_t *sarray, void *key) {
  unsigned int a[2] = { sarray->hash.start, sarray->hash.stop }, m = sarray->first_test;

  while (a[0] != a[1]) {
    unsigned int d = sarray->cmp (key, sarray->chunk[m]);
    if (d == 0)
      break;
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  sarray->add_here = m;
  if (a[0] == a[1])
    return ~m;
  a[0] = m + 1;
  m = (a[0] + a[1]) >> 1;
  while (a[0] != a[1]) {
    unsigned int d = sarray->cmp (key, sarray->chunk[m]);
    d >>= sizeof (d) * 8 - 1;
    a[d] = m + 1 - d;
    m = (a[0] + a[1]) >> 1;
  }
  sarray->add_here = a[0];
  return a[0] - 1;
}

int xine_sarray_binary_search (xine_sarray_t *sarray, void *key) {
  if (!sarray)
    return ~0; /* not found */
  _xine_sarray_hash_get (sarray, key);
  sarray->first_test = (sarray->hash.start + sarray->hash.stop) >> 1;
  return sarray->find (sarray, key);
}

static int _xine_sarray_dummy_cmp (void *item1, void *item2) {
  intptr_t d = (intptr_t)item1, e = (intptr_t)item2;

  return d < e ? -1 : d > e ? 1 : 0;
}

/* Constructor */
xine_sarray_t *xine_sarray_new (size_t initial_size, xine_sarray_comparator_t cmp) {
  xine_sarray_t *new_sarray;

  if (!cmp)
    cmp = _xine_sarray_dummy_cmp;
  if (initial_size < MIN_CHUNK_SIZE)
    initial_size = MIN_CHUNK_SIZE;

  new_sarray = malloc (sizeof (*new_sarray) + initial_size * sizeof (void *));
  if (!new_sarray)
    return NULL;

  new_sarray->size            = 0;
  new_sarray->last_add[0]     = 0;
  new_sarray->last_add[1]     = 0;
  new_sarray->same_dir        = 0;
  new_sarray->hash.size       = 1;
  new_sarray->hash.dummy_table[0] = 0;
  new_sarray->hash.dummy_table[1] = 0;
  new_sarray->hash.table      = new_sarray->hash.dummy_table;
  new_sarray->hash.user_get   = _xine_sarray_dummy_hash;
  new_sarray->hash.start      = 0;
  new_sarray->hash.stop       = 0;
  new_sarray->hash.value      = 0;
  new_sarray->hash.last_value = 0;

  new_sarray->chunk_size = initial_size;
  new_sarray->cmp        = cmp;
  new_sarray->find       = _xine_sarray_find_default;
  new_sarray->chunk      = &new_sarray->default_chunk[0];
  new_sarray->mode       = XINE_SARRAY_MODE_DEFAULT;
  new_sarray->unique_test = 0;
  new_sarray->add_here    = 0;

  return new_sarray;
}

/* Destructor */
void xine_sarray_delete (xine_sarray_t *sarray) {
  if (sarray) {
    if (sarray->chunk != &sarray->default_chunk[0])
      free (sarray->chunk);
    if (sarray->hash.table != sarray->hash.dummy_table)
      free (sarray->hash.table);
    free (sarray);
  }
}

void xine_sarray_set_hash (xine_sarray_t *sarray, xine_sarray_hash_func_t hash_func, unsigned int hash_size) {
  if (!sarray)
    return;
  if (sarray->hash.user_get == hash_func)
    return;

  if (sarray->hash.table != sarray->hash.dummy_table) {
    free (sarray->hash.table);
    sarray->hash.table = sarray->hash.dummy_table;
    sarray->hash.dummy_table[1] = sarray->size;
  }
  sarray->hash.user_get = _xine_sarray_dummy_hash;
  sarray->hash.size = 1;

  if (hash_func && (hash_size > 1) && (hash_size <= 4096)) {
    unsigned int *hash_table = calloc (1, (hash_size + 1) * sizeof (*sarray->hash.table));
    if (hash_table) {
      sarray->hash.table = hash_table;
      sarray->hash.user_get = hash_func;
      sarray->hash.size = hash_size;
    }
  }
}

size_t xine_sarray_size (const xine_sarray_t *sarray) {
  return sarray ? sarray->size : 0;
}

void xine_sarray_set_mode (xine_sarray_t *sarray, unsigned int mode) {
  if (sarray) {
    sarray->mode = mode;
    sarray->find = (mode & XINE_SARRAY_MODE_FIRST) ? _xine_sarray_find_first
                 : (mode & XINE_SARRAY_MODE_LAST)  ? _xine_sarray_find_last
                 : _xine_sarray_find_default;
    sarray->unique_test = (mode & XINE_SARRAY_MODE_UNIQUE) ? 1 << (sizeof (sarray->unique_test) * 8 - 1) : 0;
  }
}

void *xine_sarray_get (xine_sarray_t *sarray, unsigned int position) {
  if (sarray) {
    if (position < sarray->size)
      return sarray->chunk[position];
  }
  return NULL;
}

void xine_sarray_clear (xine_sarray_t *sarray) {
  if (sarray) {
    unsigned int u;

    sarray->size = 0;
    sarray->last_add[0] = 0;
    sarray->last_add[1] = 0;
    sarray->same_dir = 0;
    for (u = 0; u <= sarray->hash.size; u++)
      sarray->hash.table[u] = 0;
  }
}

void xine_sarray_move_location (xine_sarray_t *sarray, void *new_ptr, unsigned int pos) {
  if (sarray && (pos < sarray->size)) {
    if (new_ptr) {
      sarray->chunk[pos] = new_ptr;
    } else {
      _xine_sarray_remove (sarray, pos);
    }
  }
}

void *xine_sarray_remove (xine_sarray_t *sarray, unsigned int pos) {
  if (!sarray)
    return NULL;
  if (pos >= sarray->size)
    return NULL;
  return _xine_sarray_remove (sarray, pos);
}

int xine_sarray_remove_ptr (xine_sarray_t *sarray, void *ptr) {
  void **here, **end;
  unsigned int u;

  if (!sarray)
    return ~0;
  here = sarray->chunk;
  end = here + sarray->size;
  *end = ptr;
  while (*here != ptr)
    here++;
  if (here >= end)
    return ~0;
  u = here - sarray->chunk;
  _xine_sarray_remove (sarray, u);
  return u;
}

static void _xine_sarray_dir (xine_sarray_t *sarray, int i) {
  /* this database is often built from already sorted items. optimize for that. */
  int d = ((sarray->last_add[1] - sarray->last_add[0]) & (i - sarray->last_add[0]))
        | ((sarray->last_add[0] - sarray->last_add[1]) & (sarray->last_add[0] - i));
  sarray->same_dir = (sarray->same_dir + 1) & (~d >> (sizeof (d) * 8 - 1));
  sarray->last_add[1] = sarray->last_add[0];
  sarray->last_add[0] = i;
  sarray->hash.last_value = sarray->hash.value;
#ifdef XINE_SARRAY_DEBUG
  printf ("sorted_array.same_dir (%p, i=%u, d=%u) = %u.\n", (void *)sarray, i, d, sarray->same_dir);
#endif
}

static int _xine_sarray_insert (xine_sarray_t *sarray, void *value) {
  if (sarray->size + 1 > sarray->chunk_size) {
    void **new_chunk;
    size_t new_size = 2 * (sarray->size + 1);

    if (sarray->chunk == &sarray->default_chunk[0]) {
      new_chunk = malloc ((new_size + 1) * sizeof (void *));
      if (!new_chunk)
        return ~sarray->add_here;
      memcpy (new_chunk, sarray->chunk, sarray->size * sizeof (void *));
    } else {
      new_chunk = realloc (sarray->chunk, (new_size + 1) * sizeof (void *));
      if (!new_chunk)
        return ~sarray->add_here;
    }
    sarray->chunk = new_chunk;
    sarray->chunk_size = new_size;
  }

  _xine_sarray_dir (sarray, sarray->add_here);

  {
    unsigned int u;
    for (u = sarray->size; u > sarray->add_here; u--)
      sarray->chunk[u] = sarray->chunk[u - 1];
    sarray->chunk[sarray->add_here] = value;
    sarray->size++;
    for (u = sarray->hash.value + 1; u <= sarray->hash.size; u++)
      sarray->hash.table[u] += 1;
  }
  return sarray->add_here;
}

int xine_sarray_add (xine_sarray_t *sarray, void *value) {
  if (sarray) {
    unsigned int pos;

    _xine_sarray_hash_get (sarray, value);
    if ((sarray->same_dir >= 2) && (sarray->hash.value == sarray->hash.last_value))
      sarray->first_test = sarray->last_add[0];
    else
      sarray->first_test = (sarray->hash.start + sarray->hash.stop) >> 1;
    pos = ~sarray->find (sarray, value);
#ifdef XINE_SARRAY_DEBUG
    printf ("sorted_array.add.num_cmp (%p) = %u.\n", (void *)sarray, sarray->num_cmp);
#endif
    if (pos & sarray->unique_test) {
      _xine_sarray_dir (sarray, ~pos);
      return pos;
    }
    return _xine_sarray_insert (sarray, value);
  }
  return 0;
}

unsigned int xine_sarray_hash_quality (xine_sarray_t *sarray) {
  unsigned int mine, maxe, sum, u /*, v */;
  /* NOTE: rational math with denominator == hash_size. */
  if (!sarray)
    return 0;
  if (sarray->hash.size <= 1)
    return 1000;
  u = sarray->size % sarray->hash.size;
  /* v = sarray->size / sarray->hash.size; */
  /* a perfect fill would be u * (v + 1) + (hash_size - u) * v.
   * this makes a minimum error of:
  mine = u * ((v + 1) * sarray->hash.size - sarray->size)
       + (sarray->hash.size - u) * (sarray->size - v * sarray->hash.size); */
  mine = u * (sarray->hash.size - u) * 2;
  /* the worst result would be all entries jamming the same hash value:
  maxe = 1 * (sarray->size * sarray->hash.size - sarray->size)
       + (sarray->hash.size - 1) * sarray->size; */
  maxe = (sarray->hash.size - 1) * sarray->size * 2;
  /* get the total error. */
  sum = 0;
  for (u = 0; u < sarray->hash.size; u++) {
    unsigned int fill = (sarray->hash.table[u + 1] - sarray->hash.table[u]) * sarray->hash.size;
    int diff = (int)sarray->size - (int)fill;
    sum += (diff < 0) ? -diff : diff;
  }
  if (sum <= mine) /** << also gets (sarray->size == 0). */
    return 1000;
  if (sum >= maxe) /** << also gets (mine >= maxe). */
    return 0;
  sum = maxe - sum;
  maxe -= mine;
  return (sum * 1000u + (maxe >> 1)) / maxe;
}
