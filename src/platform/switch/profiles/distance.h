#pragma once
typedef struct {
    float lo[3], hi[3];
    unsigned triangles, vertices, coverage;
} DistanceBox;
typedef struct {
    float eye[3];
    unsigned count;
    DistanceBox boxes[256];
} DistanceFrame;
int distance_read(DistanceFrame *out);
