#[compute]

#version 450
#VERSION_DEFINES
// Reconstruct from jittered half-resolution samples at the scene surface.
// Only fog uses the bilateral expansion in the shared raster pass.
#define LOCAL_FOG_SURFACE
#include "air_reproject_inc.glsl"
