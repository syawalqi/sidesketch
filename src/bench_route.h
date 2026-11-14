#pragma once
/* Canonical camera route and checkpoint helper shared by GTK 3 and GTK 4
 * benchmark drivers when SIDESKETCH_BENCH_CANONICAL=1 is enabled. */

#include <glib.h>
#include <json-glib/json-glib.h>
#include <math.h>

#define BENCH_CHECKPOINT_COUNT 5
#define BENCH_CANONICAL_STAGE_US 1500000.0
#define BENCH_CANONICAL_STEPS 90.0

static const double BENCH_CHECKPOINTS[BENCH_CHECKPOINT_COUNT] = {
    0.0, 0.25, 0.50, 0.75, 1.0,
};

typedef struct {
  double zoom;
  double pan_x;
  double pan_y;
} BenchCamera;

typedef struct {
  double checkpoint_u;
  double actual_u;
  double zoom;
  double pan_x;
  double pan_y;
} BenchKeyframe;

typedef struct {
  BenchCamera stage_start;
  BenchCamera stage_end;
  BenchKeyframe keyframes[BENCH_CHECKPOINT_COUNT];
  int next_checkpoint;
  int stage0_w;
  int stage0_h;
} BenchRouteState;

static inline double bench_route_pan_distance(double pos) {
  double phase = fmod(pos, 80.0);
  return MIN(phase, 80.0 - phase);
}

static inline BenchCamera bench_route_eval(int stage, double initial_zoom,
                                           double origin_x, double origin_y,
                                           int s0_w, int s0_h,
                                           int cur_w, int cur_h,
                                           gboolean long_pan, double u) {
  double dx = long_pan ? 32.0 : 0.8;
  double dy = long_pan ? 8.0 : 0.6;
  u = CLAMP(u, 0.0, 1.0);
  double pos = u * BENCH_CANONICAL_STEPS;

  if (stage == 0) {
    double d = bench_route_pan_distance(pos);
    return (BenchCamera){
        .zoom = initial_zoom,
        .pan_x = -origin_x * initial_zoom + d * dx,
        .pan_y = -origin_y * initial_zoom + d * dy,
    };
  }

  /* End of Stage 0 (u=1 -> distance=10), center-preserved into cur_w x cur_h. */
  double s1_start_px =
      (-origin_x * initial_zoom + 10.0 * dx) + (cur_w - s0_w) * 0.5;
  double s1_start_py =
      (-origin_y * initial_zoom + 10.0 * dy) + (cur_h - s0_h) * 0.5;

  if (stage == 1) {
    double d = bench_route_pan_distance(pos);
    return (BenchCamera){
        .zoom = initial_zoom,
        .pan_x = s1_start_px + d * dx,
        .pan_y = s1_start_py + d * dy,
    };
  }

  /* End of Stage 1 (distance=10) defines Stage 2/3 viewport center. */
  double cx = cur_w * 0.5;
  double cy = cur_h * 0.5;
  double s1_end_px = s1_start_px + 10.0 * dx;
  double s1_end_py = s1_start_py + 10.0 * dy;
  double world_cx = (cx - s1_end_px) / initial_zoom;
  double world_cy = (cy - s1_end_py) / initial_zoom;

  if (stage == 2) {
    double phase = fmod(pos, 32.0);
    double exponent = MIN(phase, 32.0 - phase);
    double z = CLAMP(initial_zoom * pow(1.2, exponent), LD_MIN_ZOOM,
                     LD_MAX_ZOOM);
    return (BenchCamera){
        .zoom = z,
        .pan_x = cx - world_cx * z,
        .pan_y = cy - world_cy * z,
    };
  }

  if (stage == 3) {
    /* Independently specified Stage 3 base zoom matching canonical Stage 2 end. */
    double s3_base =
        CLAMP(initial_zoom * pow(1.2, 6.0), LD_MIN_ZOOM, LD_MAX_ZOOM);
    double phase = fmod(pos, 32.0);
    double exponent =
        phase < 16.0 ? MIN(phase, 6.0) : 6.0 - MIN(phase - 16.0, 6.0);
    double z = CLAMP(s3_base * pow(1.15, exponent), LD_MIN_ZOOM, LD_MAX_ZOOM);
    return (BenchCamera){
        .zoom = z,
        .pan_x = cx - world_cx * z,
        .pan_y = cy - world_cy * z,
    };
  }

  /* Stage 4: explicit reset and repeat pan in fullscreen allocation. */
  double d = bench_route_pan_distance(pos);
  return (BenchCamera){
      .zoom = initial_zoom,
      .pan_x = -origin_x * initial_zoom + d * dx,
      .pan_y = -origin_y * initial_zoom + d * dy,
  };
}

static inline void bench_route_begin_stage(BenchRouteState *r, int stage,
                                           double initial_zoom, double origin_x,
                                           double origin_y, int cur_w, int cur_h,
                                           gboolean long_pan) {
  if (stage == 0) {
    r->stage0_w = cur_w;
    r->stage0_h = cur_h;
  }
  r->next_checkpoint = 0;
  r->stage_start = bench_route_eval(stage, initial_zoom, origin_x, origin_y,
                                    r->stage0_w, r->stage0_h, cur_w, cur_h,
                                    long_pan, 0.0);
  r->stage_end = r->stage_start;
}

static inline void bench_route_record_progress(BenchRouteState *r, double u,
                                               BenchCamera cam) {
  r->stage_end = cam;
  while (r->next_checkpoint < BENCH_CHECKPOINT_COUNT) {
    double cp = BENCH_CHECKPOINTS[r->next_checkpoint];
    gboolean reached = (cp < 1.0) ? (u >= cp - 1e-12) : (u >= 1.0 - 1e-12);
    if (!reached)
      break;
    r->keyframes[r->next_checkpoint++] = (BenchKeyframe){
        .checkpoint_u = cp,
        .actual_u = u,
        .zoom = cam.zoom,
        .pan_x = cam.pan_x,
        .pan_y = cam.pan_y,
    };
  }
}

static inline void bench_route_write_json(JsonObject *o,
                                          const BenchRouteState *r) {
  json_object_set_boolean_member(o, "canonical_route", TRUE);
  json_object_set_double_member(o, "stage_start_pan_x", r->stage_start.pan_x);
  json_object_set_double_member(o, "stage_start_pan_y", r->stage_start.pan_y);
  json_object_set_double_member(o, "stage_end_pan_x", r->stage_end.pan_x);
  json_object_set_double_member(o, "stage_end_pan_y", r->stage_end.pan_y);
  JsonArray *kfs = json_array_new();
  for (int i = 0; i < r->next_checkpoint; i++) {
    JsonObject *kf = json_object_new();
    json_object_set_double_member(kf, "checkpoint_u",
                                  r->keyframes[i].checkpoint_u);
    json_object_set_double_member(kf, "actual_u", r->keyframes[i].actual_u);
    json_object_set_double_member(kf, "zoom", r->keyframes[i].zoom);
    json_object_set_double_member(kf, "pan_x", r->keyframes[i].pan_x);
    json_object_set_double_member(kf, "pan_y", r->keyframes[i].pan_y);
    json_array_add_object_element(kfs, kf);
  }
  json_object_set_array_member(o, "keyframes", kfs);
}
