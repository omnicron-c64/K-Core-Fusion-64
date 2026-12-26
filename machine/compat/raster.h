#pragma once
#include "types.h"
/* RAD Kawari: replaces VICE's raster/canvas layer. The VIC-II renders each
   line into vicii.dbuf; kawari_glue copies it into the frame buffer. */
struct video_canvas_s;
typedef struct raster_s { struct video_canvas_s *canvas; } raster_t;
