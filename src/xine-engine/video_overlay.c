/*
 * Copyright (C) 2000-2022 the xine project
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
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>

#include <xine/buffer.h>
#include <xine/xine_internal.h>
#include <xine/sorted_array.h>
#include <xine/xineutils.h>
#include <xine/video_overlay.h>

#include "bswap.h"

/*
#define LOG_DEBUG
*/

typedef struct video_overlay_showing_s {
  int32_t	handle; /* -1 means not allocated */
} video_overlay_showing_t;


typedef struct video_overlay_s {
  video_overlay_manager_t   video_overlay;

  xine_t                   *xine;

  video_overlay_event_t     ebuf[MAX_EVENTS];

  pthread_mutex_t           events_mutex;
  xine_sarray_t            *event_wait, *event_free;

  pthread_mutex_t           objects_mutex;
  video_overlay_object_t    objects[MAX_OBJECTS];
  pthread_mutex_t           showing_mutex;
  video_overlay_showing_t   showing[MAX_SHOWING];
  int                       showing_changed;
} video_overlay_t;


static void add_showing_handle( video_overlay_t *this, int32_t handle )
{
  int i;

  pthread_mutex_lock( &this->showing_mutex );
  this->showing_changed++;

  for( i = 0; i < MAX_SHOWING; i++ )
    if( this->showing[i].handle == handle )
      break; /* already showing */

  if( i == MAX_SHOWING ) {
    for( i = 0; i < MAX_SHOWING && this->showing[i].handle >= 0; i++ )
      ;

    if( i != MAX_SHOWING )
      this->showing[i].handle = handle;
    else
      xprintf(this->xine, XINE_VERBOSITY_DEBUG, "video_overlay: error: no showing slots available\n");
  }

  pthread_mutex_unlock( &this->showing_mutex );
}

static void remove_showing_handle( video_overlay_t *this, int32_t handle )
{
  int i;

  pthread_mutex_lock( &this->showing_mutex );
  this->showing_changed++;

  for( i = 0; i < MAX_SHOWING; i++ ) {
    if( this->showing[i].handle == handle ) {
      this->showing[i].handle = -1;
    }
  }

  pthread_mutex_unlock( &this->showing_mutex );
}

static void _video_overlay_event_free (video_overlay_t *this, video_overlay_event_t *event) {
  if (event->object.overlay) {
    _x_freep (&event->object.overlay->rle);
    _x_freep (&event->object.overlay);
  }
  event->event_type = OVERLAY_EVENT_NULL;
  xine_sarray_add (this->event_free, event);
}

static void remove_events_handle( video_overlay_t *this, int32_t handle, int lock )
{
  video_overlay_event_t *event;
  int i;

  if( lock )
    pthread_mutex_lock( &this->events_mutex );

  for (i = 0; (event = xine_sarray_get (this->event_wait, i)) != NULL; ) {
    if (event->object.handle == handle) {
      xine_sarray_remove (this->event_wait, i);
      _video_overlay_event_free (this, event);
    } else {
      i++;
    }
  }

  if( lock )
    pthread_mutex_unlock( &this->events_mutex );
}


/*
  allocate a handle from the object pool (exported function)
 */
static int32_t video_overlay_get_handle(video_overlay_manager_t *this_gen, int object_type ) {
  video_overlay_t *this = (video_overlay_t *) this_gen;
  int n;

  pthread_mutex_lock( &this->objects_mutex );

  for( n=0; n < MAX_OBJECTS && this->objects[n].handle > -1; n++ )
    ;

  if (n == MAX_OBJECTS) {
    n = -1;
  } else {
    this->objects[n].handle = n;
    this->objects[n].object_type = object_type;
  }

  pthread_mutex_unlock( &this->objects_mutex );
  return n;
}

/*
  free a handle from the object pool (internal function)
 */
static void internal_video_overlay_free_handle(video_overlay_t *this, int32_t handle) {

  pthread_mutex_lock( &this->objects_mutex );

  if( this->objects[handle].overlay ) {
    set_argb_layer_ptr(&this->objects[handle].overlay->argb_layer, NULL);

    _x_freep( &this->objects[handle].overlay->rle );
    _x_freep( &this->objects[handle].overlay );
  }
  this->objects[handle].handle = -1;

  pthread_mutex_unlock( &this->objects_mutex );
}

/*
   exported free handle function. must take care of removing the object
   from showing and events lists.
*/
static void video_overlay_free_handle(video_overlay_manager_t *this_gen, int32_t handle) {
  video_overlay_t *this = (video_overlay_t *) this_gen;

  remove_showing_handle(this,handle);
  remove_events_handle(this,handle,1);
  internal_video_overlay_free_handle(this,handle);
}


static void video_overlay_reset (video_overlay_t *this) {
  int i;

  pthread_mutex_lock (&this->events_mutex);
  xine_sarray_clear (this->event_free);
  xine_sarray_clear (this->event_wait);
  for (i = 0; i < MAX_EVENTS; i++) {
    this->ebuf[i].event_type = 0;
    this->ebuf[i].object.overlay = NULL;
    this->ebuf[i].object.palette = NULL;
    xine_sarray_add (this->event_free, this->ebuf + i);
  }
  pthread_mutex_unlock (&this->events_mutex);

  pthread_mutex_lock( &this->showing_mutex );
  for( i = 0; i < MAX_SHOWING; i++ )
    this->showing[i].handle = -1;

  for (i=0; i < MAX_OBJECTS; i++) {
    internal_video_overlay_free_handle(this, i);
  }

  this->showing_changed = 0;
  pthread_mutex_unlock( &this->showing_mutex );
}


static void video_overlay_init (video_overlay_manager_t *this_gen) {

  video_overlay_t *this = (video_overlay_t *) this_gen;

  pthread_mutex_init (&this->events_mutex,NULL);
  pthread_mutex_init (&this->objects_mutex,NULL);
  pthread_mutex_init (&this->showing_mutex,NULL);

  video_overlay_reset(this);
}


/* add an event to the events queue, sort the queue based on vpts.
 * This can be the API entry point for DVD subtitles.
 * One calls this function with an event, the event contains an overlay
 * and a vpts when to action/process it. vpts of 0 means action the event now.
 * One also has a handle, so one can match show and hide events.
 *
 * note: on success event->object.overlay is "taken" (caller will not have access
 *       to overlay data including rle).
 * note2: handle will not be freed on HIDE events
 *        the handle is removed from the currently showing list.
 */
static int32_t video_overlay_add_event(video_overlay_manager_t *this_gen,  void *event_gen ) {
  video_overlay_event_t *event = (video_overlay_event_t *) event_gen;
  video_overlay_t *this = (video_overlay_t *) this_gen;

  pthread_mutex_lock (&this->events_mutex);

  if (xine_sarray_size (this->event_free) > 0) {
    video_overlay_event_t *new_event = xine_sarray_get (this->event_free, 0);

    xine_sarray_remove (this->event_free, 0);

    /* memcpy everything except the actual image */
    new_event->event_type = event->event_type;
    new_event->vpts = event->vpts;
    new_event->object.handle = event->object.handle;
    new_event->object.pts = event->object.pts;

    if (new_event->object.overlay) {
      xprintf (this->xine, XINE_VERBOSITY_DEBUG, "video_overlay: add_event: event->object.overlay was not freed!\n");
    }

    if (event->object.overlay) {
      new_event->object.overlay = malloc (sizeof (vo_overlay_t));
      if (new_event->object.overlay) {
        int i;
        xine_fast_memcpy (new_event->object.overlay, event->object.overlay, sizeof (vo_overlay_t));
        for (i = 0; i < OVL_PALETTE_SIZE; i++) {
          if (new_event->object.overlay->trans[i] >= OVL_MAX_OPACITY)
            new_event->object.overlay->trans[i] = OVL_MAX_OPACITY;
          if (new_event->object.overlay->hili_trans[i] >= OVL_MAX_OPACITY)
            new_event->object.overlay->hili_trans[i] = OVL_MAX_OPACITY;
        }
        /* We took the callers rle and data, therefore it will be our job to free it */
        /* clear callers overlay so it will not be freed twice */
        memset (event->object.overlay, 0, sizeof (vo_overlay_t));
      }
    } else {
      new_event->object.overlay = NULL;
    }

    xine_sarray_add (this->event_wait, new_event);
    pthread_mutex_unlock (&this->events_mutex);
    return new_event - this->ebuf;
  } else {
    pthread_mutex_unlock (&this->events_mutex);
    xprintf (this->xine, XINE_VERBOSITY_DEBUG, "video_overlay:No spare subtitle event slots\n");
    return -1;
  }
}


/* not currently used. James might need this for debugging menu stuff */
#ifdef LOG_DEBUG
static void video_overlay_print_overlay( vo_overlay_t *ovl ) {
  printf ("video_overlay: OVERLAY to show\n");
  printf ("video_overlay: \tx = %d y = %d width = %d height = %d\n",
	  ovl->x, ovl->y, ovl->width, ovl->height );
  printf ("video_overlay: \tclut [%x %x %x %x]\n",
	  ovl->color[0], ovl->color[1], ovl->color[2], ovl->color[3]);
  printf ("video_overlay: \ttrans [%d %d %d %d]\n",
	  ovl->trans[0], ovl->trans[1], ovl->trans[2], ovl->trans[3]);
  printf ("video_overlay: \tclip top=%d bottom=%d left=%d right=%d\n",
	  ovl->hili_top, ovl->hili_bottom, ovl->hili_left, ovl->hili_right);
  printf ("video_overlay: \tclip_clut [%x %x %x %x]\n",
	  ovl->hili_color[0], ovl->hili_color[1], ovl->hili_color[2], ovl->hili_color[3]);
  printf ("video_overlay: \thili_trans [%d %d %d %d]\n",
	  ovl->hili_trans[0], ovl->hili_trans[1], ovl->hili_trans[2], ovl->hili_trans[3]);
  return;
}
#endif

/*
   process overlay events
   if vpts == 0 will process everything now (used in flush)
   return true if something has been processed
*/
static int video_overlay_event( video_overlay_t *this, int64_t vpts ) {
  int32_t      handle;
  video_overlay_event_t *event;
  int          processed = 0;

  pthread_mutex_lock (&this->events_mutex);

  for (; ((event = xine_sarray_get (this->event_wait, 0)) != NULL) && ((vpts > event->vpts) || (vpts == 0)); ) {
    processed++;
    handle = event->object.handle;
#ifdef LOG_DEBUG
    printf ("video_overlay: video_overlay_event: handle = %d\n", handle);
#endif
    _x_assert (handle >= 0);
    if (handle < 0)
      break;

    switch (event->event_type) {
      case OVERLAY_EVENT_SHOW:
#ifdef LOG_DEBUG
        printf ("video_overlay: SHOW SPU NOW\n");
#endif
        if (event->object.overlay != NULL) {
#ifdef LOG_DEBUG
          video_overlay_print_overlay (event->object.overlay);
#endif
          /* this->objects[handle].overlay is about to be
           * overwritten by this event data. make sure we free it if needed.
           */
          remove_showing_handle(this,handle);
          internal_video_overlay_free_handle(this, handle);

          this->objects[handle].handle = handle;
          if( this->objects[handle].overlay ) {
            xprintf(this->xine, XINE_VERBOSITY_DEBUG, "video_overlay: error: object->overlay was not freed!\n");
          }
          this->objects[handle].overlay = event->object.overlay;
          this->objects[handle].pts = event->object.pts;
          event->object.overlay = NULL;

          add_showing_handle( this, handle );
        }
        break;

      case OVERLAY_EVENT_HIDE:
#ifdef LOG_DEBUG
        printf ("video_overlay: HIDE SPU NOW\n");
#endif
        /* free any overlay associated with this event */
        if (event->object.overlay != NULL) {
          set_argb_layer_ptr (&event->object.overlay->argb_layer, NULL);

          _x_freep (&event->object.overlay->rle);
          _x_freep (&event->object.overlay);
        }
        remove_showing_handle( this, handle );
        break;

      case OVERLAY_EVENT_FREE_HANDLE:
#ifdef LOG_DEBUG
        printf ("video_overlay: FREE SPU NOW\n");
#endif
        /* free any overlay associated with this event */
        if (event->object.overlay != NULL) {
          set_argb_layer_ptr (&event->object.overlay->argb_layer, NULL);

          _x_freep (&event->object.overlay->rle);
          _x_freep (&event->object.overlay);
        }
        /* this avoid removing this_event from the queue
         * (it will be removed at the end of this loop) */
        event->object.handle = -1;
        remove_showing_handle(this,handle);
        remove_events_handle(this,handle,0);
        internal_video_overlay_free_handle( this, handle );
        break;


      case OVERLAY_EVENT_MENU_BUTTON:
        /* mixes palette and copy clip coords */
#ifdef LOG_DEBUG
        printf ("video_overlay:MENU BUTTON NOW\n");
#endif
#if 0
        /* This code drops buttons, where the button PTS derived from the NAV
	 * packet on DVDs does not match the SPU PTS. Practical experience shows,
	 * that this is not necessary and causes problems with some DVDs */
        if (event->object.pts != this->objects[handle].pts) {
          xprintf (this->xine, XINE_VERBOSITY_DEBUG,
		   "video_overlay:MENU BUTTON DROPPED menu pts=%lld spu pts=%lld\n",
            event->object.pts,
            this->objects[handle].pts);
          break;
        }
#endif
        if ((event->object.overlay != NULL) && (this->objects[handle].overlay)) {
          vo_overlay_t *overlay = this->objects[handle].overlay;
          vo_overlay_t *event_overlay = event->object.overlay;

#ifdef LOG_DEBUG
          printf ("video_overlay:overlay present\n");
#endif
          this->objects[handle].handle = handle;
          overlay->hili_top = event_overlay->hili_top;
          overlay->hili_bottom = event_overlay->hili_bottom;
          overlay->hili_left = event_overlay->hili_left;
          overlay->hili_right = event_overlay->hili_right;
          overlay->hili_color[0] = event_overlay->hili_color[0];
          overlay->hili_color[1] = event_overlay->hili_color[1];
          overlay->hili_color[2] = event_overlay->hili_color[2];
          overlay->hili_color[3] = event_overlay->hili_color[3];
          overlay->hili_trans[0] = event_overlay->hili_trans[0];
          overlay->hili_trans[1] = event_overlay->hili_trans[1];
          overlay->hili_trans[2] = event_overlay->hili_trans[2];
          overlay->hili_trans[3] = event_overlay->hili_trans[3];
          overlay->hili_rgb_clut = event_overlay->hili_rgb_clut;
#ifdef LOG_DEBUG
          video_overlay_print_overlay (event->object.overlay);
#endif
          add_showing_handle( this, handle );
        } else {
          xprintf (this->xine, XINE_VERBOSITY_DEBUG, "video_overlay:overlay not present\n");
        }

        if (event->object.overlay->rle) {
          xprintf (this->xine, XINE_VERBOSITY_DEBUG, "video_overlay: warning EVENT_MENU_BUTTON with rle data\n");
          _x_freep (&event->object.overlay->rle);
        }
        _x_freep (&event->object.overlay);
        break;

      default:
        xprintf (this->xine, XINE_VERBOSITY_DEBUG, "video_overlay: unhandled event type\n");
        break;
    }

    xine_sarray_remove (this->event_wait, 0);
    event->event_type = 0;
    xine_sarray_add (this->event_free, event);
  }

  pthread_mutex_unlock (&this->events_mutex);

  return processed;
}

void _x_overlay_clut_yuv2rgb(vo_overlay_t *overlay, int video_color_matrix)
{
  int cm = 10; /* ITU-R 601 (SD) */

  if (!overlay->rgb_clut) {
    uint8_t *p = (uint8_t *)overlay->color;
    if ((p[3] == 'X') && (p[7] == 'C') && (p[11] == 'M')) {
      cm = p[15];
      if ((cm >> 1) == 2) /* undefined */
        cm = video_color_matrix;
    }
    _x_clut_yuv2rgb(overlay->color, sizeof(overlay->color) / sizeof (overlay->color[0]), cm);
    overlay->rgb_clut++;
  }

  if (!overlay->hili_rgb_clut) {
    _x_clut_yuv2rgb(overlay->hili_color, sizeof (overlay->color) / sizeof (overlay->color[0]), cm);
    overlay->hili_rgb_clut++;
  }
}

static void clut_to_argb(const uint32_t *color, const uint8_t *trans, int num_items, uint32_t *argb, const char *format)
{
  int i;
  union {
    uint32_t u32;
    clut_t   c;
  } tmp ;

  if (!strcmp(format, "BGRA")) {
    for (i = 0; i < num_items; i++) {
      tmp.u32 = color[i];
      uint8_t *rgba = (uint8_t*)(argb + i);
      rgba[0] = tmp.c.cb;
      rgba[1] = tmp.c.cr;
      rgba[2] = tmp.c.y;
      rgba[3] = trans[i] * 255 / 15;
    }
  }
  else if (!strcmp(format, "RGBA")) {
    for (i = 0; i < num_items; i++) {
      tmp.u32 = color[i];
      uint8_t *rgba = (uint8_t*)(argb + i);
      rgba[0] = tmp.c.y;
      rgba[1] = tmp.c.cr;
      rgba[2] = tmp.c.cb;
      rgba[3] = trans[i] * 255 / 15;
    }
  }
  else {
    fprintf(stderr, "clut_to_argb: unknown format %s\n", format);
  }
}

#define LUT_SIZE (sizeof(overlay->color)/sizeof(overlay->color[0]))
void _x_overlay_to_argb32 (const vo_overlay_t *overlay, uint32_t *rgba_buf, int stride, const char *format) {
  const rle_elem_t *rle = overlay->rle, *rle_end = rle + overlay->num_rle;
  int lines1, lines2, lines3;
  int pixels1, pixels2, pixels3;
  int prest, pad = stride - overlay->width;
  uint32_t *rgba = rgba_buf, colors[LUT_SIZE * 2], color;

  clut_to_argb (overlay->color, overlay->trans, LUT_SIZE, colors, format);

#define GET_DIM(dest,src,max) dest = src; if (dest < 0) dest = 0; else if (dest > max) dest = max;
  GET_DIM (lines1, overlay->hili_top, overlay->height);
  GET_DIM (lines2, overlay->hili_bottom - overlay->hili_top + 1, overlay->height - lines1);
  lines3 = overlay->height - lines1 - lines2;
  GET_DIM (pixels1, overlay->hili_left, overlay->width);
  GET_DIM (pixels2, overlay->hili_right - overlay->hili_left + 1, overlay->width - pixels1);
  pixels3 = overlay->width - pixels1 - pixels2;
#undef GET_DIM
  if ((lines2 > 0) && (pixels2 > 0)) { /* highlight */
    clut_to_argb (overlay->hili_color, overlay->hili_trans, LUT_SIZE, colors + LUT_SIZE, format);
  } else {
    lines1 += lines3;
    lines2 = lines3 = 0;
    pixels1 += pixels3;
    pixels2 = pixels3 = 0;
  }

#define MAKE_LINE(offs) \
  while (1) { \
    int pleft = prest > pixels ? pixels : prest; \
    pixels -= pleft; \
    prest -= pleft; \
    while (pleft > 0) { \
      *rgba++ = color; \
      pleft--; \
    } \
    if (pixels <= 0) \
      break; \
    if (rle >= rle_end) \
      goto _fill; \
    color = colors[rle->color + offs]; \
    prest = rle->len; \
    rle++; \
  }

  prest = 0;
  color = 0;
  /* top */
  while (lines1 > 0) {
    int pixels = overlay->width;
    MAKE_LINE (0);
    rgba += pad;
    lines1--;
  }

  /* highlight */
  while (lines2 > 0) {
    /* left */
    int pixels = pixels1;
    MAKE_LINE (0);
    /* highlighted */
    if (prest > 0)
      color = colors[rle[-1].color + LUT_SIZE];
    pixels = pixels2;
    MAKE_LINE (LUT_SIZE);
    /* right */
    if (prest > 0)
      color = colors[rle[-1].color];
    pixels = pixels3;
    MAKE_LINE (0);
    rgba += pad;
    lines2--;
  }

  /* bottom */
  while (lines3 > 0) {
    int pixels = overlay->width;
    MAKE_LINE (0);
    rgba += pad;
    lines3--;
  }

#undef MAKE_LINE

  return;

  _fill:
  {
    int n;
    n = rgba_buf + stride * overlay->height - rgba;
    if (n > 0)
      memset (rgba, 0, n * sizeof (uint32_t));
  }
}
#undef LUT_SIZE

/* This is called from video_out.c
 * must call output->overlay_blend for each active overlay.
 */
static void video_overlay_multiple_overlay_blend (video_overlay_manager_t *this_gen, int64_t vpts,
						  vo_driver_t *output, vo_frame_t *vo_img, int enabled) {
  video_overlay_t *this = (video_overlay_t *) this_gen;
  int i;
  int32_t  handle;

  /* Look at next events, if current video vpts > first event on queue, process the event
   * else just continue
   */
  video_overlay_event( this, vpts );

  /* Scan through 5 entries and display any present.
   */
  pthread_mutex_lock( &this->showing_mutex );

  if( output->overlay_begin )
    output->overlay_begin(output, vo_img, this->showing_changed);

  for( i = 0; enabled && output->overlay_blend && i < MAX_SHOWING; i++ ) {
    handle=this->showing[i].handle;
    if (handle >= 0 ) {
      output->overlay_blend(output, vo_img, this->objects[handle].overlay);
    }
  }

  if( output->overlay_end )
    output->overlay_end(output, vo_img);

  this->showing_changed = 0;

  pthread_mutex_unlock( &this->showing_mutex );
}


/* this should be called on stream end or stop to make sure every
   hide event is processed.
*/
static void video_overlay_flush_events(video_overlay_manager_t *this_gen )
{
  video_overlay_t *this = (video_overlay_t *) this_gen;

  video_overlay_event( this, 0 );
}

/* this is called from video_out.c on still frames to check
   if a redraw is needed.
*/
static int video_overlay_redraw_needed(video_overlay_manager_t *this_gen, int64_t vpts )
{
  video_overlay_t *this = (video_overlay_t *) this_gen;

  video_overlay_event( this, vpts );
  return this->showing_changed;
}


static void video_overlay_dispose(video_overlay_manager_t *this_gen) {

  video_overlay_t *this = (video_overlay_t *) this_gen;
  int i;

  for (i = 0; i < MAX_EVENTS; i++) {
    if (this->ebuf[i].object.overlay) {
      _x_freep (&this->ebuf[i].object.overlay->rle);
      _x_freep (&this->ebuf[i].object.overlay);
    }
  }

  for (i=0; i < MAX_OBJECTS; i++)
    internal_video_overlay_free_handle(this, i);

  xine_sarray_delete (this->event_wait);
  xine_sarray_delete (this->event_free);

  pthread_mutex_destroy (&this->events_mutex);
  pthread_mutex_destroy (&this->objects_mutex);
  pthread_mutex_destroy (&this->showing_mutex);

  free (this);
}


static int _video_overlay_event_append (void *a, void *b) {
  (void)a;
  (void)b;
  return 1;
}

static int _video_overlay_event_cmp (void *a, void *b) {
  video_overlay_event_t *d = (video_overlay_event_t *)a;
  video_overlay_event_t *e = (video_overlay_event_t *)b;
  return (d->vpts < e->vpts) ? -1 : (d->vpts > e->vpts) ? 1 : 0;
}

video_overlay_manager_t *_x_video_overlay_new_manager (xine_t *xine) {

  int i;
  video_overlay_t *this = calloc (1, sizeof (*this));
  if (!this)
    return NULL;

  this->event_free = xine_sarray_new (MAX_EVENTS, _video_overlay_event_append);
  xine_sarray_set_mode (this->event_free, XINE_SARRAY_MODE_LAST);
  this->event_wait = xine_sarray_new (MAX_EVENTS, _video_overlay_event_cmp);
  xine_sarray_set_mode (this->event_wait, XINE_SARRAY_MODE_LAST);

#ifndef HAVE_ZERO_SAFE_MEM
  for (i = 0; i < MAX_EVENTS; i++) {
    this->ebuf[i].object.overlay = NULL;
    this->ebuf[i].event_type = 0;
  }
#endif

  for (i = 0; i < MAX_OBJECTS; i++) {
    this->objects[i].handle = -1;
#ifndef HAVE_ZERO_SAFE_MEM
    this->objects[i].object_type = 0;
    this->objects[i].pts = 0;
    this->objects[i].overlay = NULL;
    this->objects[i].palette = NULL;
    this->objects[i].palette_type = 0;
#endif
  }
  for (i = 0; i < MAX_SHOWING; i++) {
    this->showing[i].handle = -1;
  }

  this->xine                              = xine;
  this->video_overlay.init                = video_overlay_init;
  this->video_overlay.dispose             = video_overlay_dispose;
  this->video_overlay.get_handle          = video_overlay_get_handle;
  this->video_overlay.free_handle         = video_overlay_free_handle;
  this->video_overlay.add_event           = video_overlay_add_event;
  this->video_overlay.flush_events        = video_overlay_flush_events;
  this->video_overlay.redraw_needed       = video_overlay_redraw_needed;
  this->video_overlay.multiple_overlay_blend = video_overlay_multiple_overlay_blend;

  return &this->video_overlay;
}
