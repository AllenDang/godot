// SPDX-License-Identifier: BSD-3-Clause
// Copyright Contributors to the OpenColorIO Project.

#ifndef INCLUDED_OCIO_ACES2COLORLIB_H
#define INCLUDED_OCIO_ACES2COLORLIB_H


#include "MatrixLib.h"

#include <cmath>

namespace godot_ocio
{

namespace ACES2
{

struct Chromaticities {
    double x,y;
    constexpr Chromaticities(double X,double Y) : x(X),y(Y) {}
};
struct Primaries {
    Chromaticities r,g,b,w;
    constexpr Primaries(Chromaticities R,Chromaticities G,Chromaticities B,Chromaticities W) : r(R),g(G),b(B),w(W) {}
};
inline m33f RGBtoXYZ_f33(const Primaries &c) {
    m33f columns = {float(c.r.x),float(c.g.x),float(c.b.x),float(c.r.y),float(c.g.y),float(c.b.y),
                    float(1-c.r.x-c.r.y),float(1-c.g.x-c.g.y),float(1-c.b.x-c.b.y)};
    const f3 white = {float(c.w.x/c.w.y),1.f,float((1-c.w.x-c.w.y)/c.w.y)};
    const f3 scale=mult_f3_f33(white,invert_f33(columns));
    for (unsigned i=0;i<9;i++) columns[i]*=scale[i%3];
    return columns;
}
inline m33f XYZtoRGB_f33(const Primaries &p) { return invert_f33(RGBtoXYZ_f33(p)); }
inline m33f RGBtoRGB_f33(const Primaries &Csrc, const Primaries &Cdst)
{
    return mult_f33_f33(XYZtoRGB_f33(Cdst), RGBtoXYZ_f33(Csrc));
}

constexpr m33f Identity_M33 = {
    1.f, 0.f, 0.f,
    0.f, 1.f, 0.f,
    0.f, 0.f, 1.f
};

} // ACES2 namespace


} // OCIO namespace

#endif
