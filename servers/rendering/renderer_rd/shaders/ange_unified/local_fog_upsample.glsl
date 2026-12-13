#[compute]

#version 450
#VERSION_DEFINES
// Reconstruct from jittered half-resolution samples at the scene surface.
// The final depth bilateral expansion is shared with the cloud raster pass.
#define LOCAL_FOG_SURFACE
#include "air_reproject_inc.glsl"
