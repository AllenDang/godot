// SPDX-License-Identifier: BSD-3-Clause
// OpenColorIO v2.5.0, Copyright Contributors to the OpenColorIO Project.
// See thirdparty/aces2/LICENSE. Scene-linear Rec.709 to display-linear Rec.709.
struct AcesHue {
  float reach, hue, cusp_j, cusp_m, cusp_gamma;
};
layout(std430, set=0, binding=4) readonly buffer DisplayCalibration {
  vec4 tone, chroma, gamut;
  ivec2 search, padding;
  AcesHue rows[];
} display;
vec3 cusp_at(int i) {
  return vec3(display.rows[i].cusp_j, display.rows[i].cusp_m, display.rows[i].cusp_gamma);
}

// Declaration of all helper methods

float ocio_reach_m_table_0_sample(float h)
{
  float i_base = floor(h);
  float i_lo = i_base + 1;
  float i_hi = i_lo + 1;
  float lo = display.rows[int(i_lo)].reach;
  float hi = display.rows[int(i_hi)].reach;
  float t = h - i_base;
  return mix(lo, hi, t);
}
float ocio_tonescale_fwd0(float J)
{
  float A = 0.0323680267 * pow(abs(J) * 0.00999999978, 0.879464149);
  float Y = pow(( 27.1299992 * A) / (1.0f - A), 2.3809523809523809);
  float f = display.tone.x * pow(Y / (Y + display.tone.y), display.tone.z);
  float Y_ts = max(0.0, f * f / (f + display.tone.w));
  float F_L_Y = pow(0.79370057210326195 * Y_ts, 0.42);
  float J_ts = 100. * pow((F_L_Y / ( 27.1299992 + F_L_Y)) * 30.8946857, 1.13705599);
  return sign(J) * J_ts;
}
float ocio_toe_fwd0(float x, float limit, float k1_in, float k2_in)
{
  float k2 = max(k2_in, 0.001);
  float k1 = sqrt(k1_in * k1_in + k2 * k2);
  float k3 = (limit + k1) / (limit + k2);
  return (x > limit) ? x : 0.5 * (k3 * x - k1 + sqrt((k3 * x - k1) * (k3 * x - k1) + 4.0 * k2 * k3 * x));
}
vec3 ocio_gamut_cusp_table_0_sample(float h)
{
  int i = int(h) + 1;
  int i_lo = int(max(float(0), float(i + display.search.x)));
  int i_hi = int(min(float(361), float(i + display.search.y)));
  while (i_lo + 1 < i_hi)
  {
    float hcur = display.rows[i].hue;
    if (h > hcur)
    {
      i_lo = i;
    }
    else
    {
      i_hi = i;
    }
    i = (i_lo + i_hi) / 2;
  }
  vec3 lo = cusp_at(int(i_hi - 1));
  vec3 hi = cusp_at(int(i_hi));
  float t = (h - display.rows[i_hi - 1].hue) / (display.rows[i_hi].hue - display.rows[i_hi - 1].hue);
  return mix(lo, hi, t);
}
float ocio_get_focus_gain0(float J, float cuspJ)
{
  float thr = mix(cuspJ, display.gamut.x, 0.300000);
  if (J > thr)
  {
    float gain = ( display.gamut.x - thr) / max(0.0001, display.gamut.x - J);
    gain = log(gain)/log(10.0);
    return gain * gain + 1.0;
  }
  else
  {
    return 1.0;
  }
}
float ocio_solve_J_intersect0(float J, float M, float focusJ, float slope_gain)
{
  float M_scaled = M / slope_gain;
  float a = M_scaled / focusJ;
  if (J < focusJ)
  {
    float b = 1.0 - M_scaled;
    float c = -J;
    float det =  b * b - 4.f * a * c;
    float root =  sqrt(det);
    return -2.0 * c / (b + root);
  }
  else
  {
    float b = - (1.0 + M_scaled + display.gamut.x * a);
    float c = display.gamut.x * M_scaled + J;
    float det =  b * b - 4.f * a * c;
    float root =  sqrt(det);
    return -2.0 * c / (b - root);
  }
}
float ocio_find_gamut_boundary_intersection0(vec2 JM_cusp, float gamma_top_inv, float gamma_bottom_inv, float J_intersect_source, float J_intersect_cusp, float slope)
{
  float M_boundary_lower = J_intersect_cusp * pow(J_intersect_source / J_intersect_cusp, gamma_bottom_inv) / (JM_cusp.r / JM_cusp.g - slope);
  float M_boundary_upper = JM_cusp.g * (display.gamut.x - J_intersect_cusp) * pow((display.gamut.x - J_intersect_source) / (display.gamut.x - J_intersect_cusp), gamma_top_inv) / (slope * JM_cusp.g + display.gamut.x - JM_cusp.r);
  float smin = 0.0;
  {
    float a = M_boundary_lower;
    float b = M_boundary_upper;
    float s = 0.119999997 * JM_cusp.g;
    float h = max(s - abs(a - b), 0.0) / s;
    smin = min(a, b) - h * h * h * s * 0.16666666666666666;
  }
  return smin;
}
float ocio_remap_M_fwd0(float M, float gamut_boundary_M, float reach_boundary_M)
{
  float boundary_ratio = gamut_boundary_M / reach_boundary_M;
  float proportion = max(boundary_ratio, 0.75);
  float threshold = proportion * gamut_boundary_M;
  if (proportion >= 1.0f || M <= threshold)
  {
    return M;
  }
  float m_offset = M - threshold;
  float gamut_offset = gamut_boundary_M - threshold;
  float reach_offset = reach_boundary_M - threshold;
  float scale = reach_offset / ((reach_offset / gamut_offset) - 1.0f);
  float nd = m_offset / scale;
  return threshold + scale * nd / (1.0f + nd);
}
vec3 ocio_gamut_compress0(vec3 JMh, float Jx, vec3 JMGcusp, float reachMaxM)
{
  float J = JMh.r;
  float M = JMh.g;
  float h = JMh.b;
  if (M <= 0.0 || J > display.gamut.x)
  {
    return vec3(J, 0.0, h);
  }
  else
  {
    vec2 JMcusp = JMGcusp.rg;
    float focusJ = mix(JMcusp.r, display.gamut.y, min(1.0, 1.300000 - (JMcusp.r / display.gamut.x)));
    float slope_gain = display.gamut.z * ocio_get_focus_gain0(Jx, JMcusp.r);
    float J_intersect_source = ocio_solve_J_intersect0(JMh.r, JMh.g, focusJ, slope_gain);
    float gamut_slope = (J_intersect_source < focusJ) ? J_intersect_source : (display.gamut.x - J_intersect_source);
    gamut_slope = gamut_slope * (J_intersect_source - focusJ) / (focusJ * slope_gain);
    float gamma_top_inv = JMGcusp.b;
    float gamma_bottom_inv = display.gamut.w;
    float J_intersect_cusp = ocio_solve_J_intersect0(JMcusp.r, JMcusp.g, focusJ, slope_gain);
    float gamutBoundaryM = ocio_find_gamut_boundary_intersection0(JMcusp, gamma_top_inv, gamma_bottom_inv, J_intersect_source, J_intersect_cusp, gamut_slope);
    if (gamutBoundaryM <= 0.0)
    {
      return vec3(J, 0.0, h);
    }
    float reachBoundaryM = display.gamut.x * pow(J_intersect_source / display.gamut.x,  0.879464149);
    reachBoundaryM = reachBoundaryM / ((display.gamut.x / reachMaxM) - gamut_slope);
    float remapped_M = ocio_remap_M_fwd0(M, gamutBoundaryM, reachBoundaryM);
    float remapped_J = J_intersect_source + remapped_M * gamut_slope;
    return vec3(remapped_J, remapped_M, h);
  }
}

// Declaration of the OCIO shader function

vec4 aces2_output_ex(vec4 inPixel, bool input_is_ap1)
{
  vec4 outColor = inPixel;

  // Add Matrix processing (skip Rec.709 -> AP1 when working color space is already ACEScg AP1)

  if (!input_is_ap1) {
    vec4 res = vec4(outColor.rgb.r, outColor.rgb.g, outColor.rgb.b, outColor.a);
    vec4 tmp = res;
    res = mat4(0.61309741117081606, 0.070193709908839344, 0.02061559221865043, 0., 0.33952316347458622, 0.91635386633565452, 0.10956979255116646, 0., 0.047379464860622507, 0.013452358939758586, 0.86981464117554308, 0., 0., 0., 0., 1.) * tmp;
    outColor.rgb = vec3(res.x, res.y, res.z);
    outColor.a = res.w;
  }

  // Add Range processing

  {
    outColor.rgb = max(vec3(0., 0., 0.), outColor.rgb);
    outColor.rgb = min(vec3(1024., 1024., 1024.), outColor.rgb);
  }

  // Add Matrix processing

  {
    vec4 res = vec4(outColor.rgb.r, outColor.rgb.g, outColor.rgb.b, outColor.a);
    vec4 tmp = res;
    res = mat4(0.69545224135745176, 0.044794563372037646, -0.0055258825581135443, 0., 0.14067869647029416, 0.85967111845642163, 0.0040252103059786586, 0., 0.16386906217225403, 0.095534318171540358, 1.0015006722521349, 0., 0., 0., 0., 1.) * tmp;
    outColor.rgb = vec3(res.x, res.y, res.z);
    outColor.a = res.w;
  }

  // Add FixedFunction 'ACES_OutputTransform20 (Forward)' processing

  {

    // Add RGB to JMh

    vec3 JMh;
    vec3 Aab;
    {
      {
        vec3 lms = mat3(0.445181042, 0.123734146, 0.0117007261, 0.34964928, 0.613643706, 0.0280607939, -0.00112973328, 0.0563228093, 0.753939092) * outColor.rgb;
        vec3 F_L_v = pow(abs(lms), vec3(0.419999987, 0.419999987, 0.419999987));
        vec3 rgb_a = (sign(lms) * F_L_v) / ( 27.1299992 + F_L_v);
        Aab = mat3(20.2588081, 15480., 1720., 10.1294041, -16887.2734, 1720., 0.506470203, 1407.27271, -3440.) * rgb_a.rgb;
      }
      {
        if (Aab.r <= 0.0)
        {
          JMh.rgb = vec3(0., 0., 0.);
        }
        else
        {
          float J = 100. * pow(Aab.r, 1.13705599);
          float M = (J == 0.0) ? 0.0 : sqrt(Aab.g * Aab.g + Aab.b * Aab.b);
          float h = (Aab.g == 0.0) ? 0.0 : atan(Aab.b, Aab.g) * 57.29577951308238;
          h = h - floor(h / 360.0) * 360.0;
          h = (h < 0.0) ? h + 360.0 : h;
          JMh.rgb = vec3(J, M, h);
        }
      }
      outColor.rgb = JMh;
    }
    float h_rad = outColor.b * 0.0174532924;
    float cos_hr = cos(h_rad);
    float sin_hr = sin(h_rad);

    // Add ToneScale and ChromaCompress (fwd)

    float J_ts = ocio_tonescale_fwd0(outColor.r);
    // Sample tables (fwd)
    float reachMaxM = ocio_reach_m_table_0_sample(outColor.b);

    {
      float J = outColor.r;
      float M = outColor.g;
      float h = outColor.b;
      float M_cp = M;
      if (M != 0.0)
      {
        float nJ = J_ts / display.gamut.x;
        float snJ = max(0.0, 1.0 - nJ);
        float Mnorm;
        {
          float cos_hr2 = 2.0 * cos_hr * cos_hr - 1.0;
          float sin_hr2 = 2.0 * cos_hr * sin_hr;
          float cos_hr3 = 4.0 * cos_hr * cos_hr * cos_hr - 3.0 * cos_hr;
          float sin_hr3 = 3.0 * sin_hr - 4.0 * sin_hr * sin_hr * sin_hr;
          vec3 cosines = vec3(cos_hr, cos_hr2, cos_hr3);
          vec3 cosine_weights = display.chroma.x * vec3(11.34072,16.46899,7.88380);
          vec3 sines = vec3(sin_hr, sin_hr2, sin_hr3);
          vec3 sine_weights = display.chroma.x * vec3(14.66441,-6.37224,9.19364);
          Mnorm = dot(cosines, cosine_weights) + dot(sines, sine_weights) + display.chroma.x * 77.12896;
        }
        float limit = pow(nJ, 0.879464149) * reachMaxM / Mnorm;
        M_cp = M * pow(J_ts / J, 0.879464149);
        M_cp = M_cp / Mnorm;
        M_cp = limit - ocio_toe_fwd0(limit - M_cp, limit - 0.001, snJ * display.chroma.y, sqrt(nJ * nJ + display.chroma.z));
        M_cp = ocio_toe_fwd0(M_cp, limit, nJ * display.chroma.w, snJ);
        M_cp = M_cp * Mnorm;
      }
      outColor.rgb = vec3(J_ts, M_cp, h);
    }

    // Add GamutCompress (fwd)

    {
      vec3 JMGcusp = ocio_gamut_cusp_table_0_sample(outColor.b);
      outColor.rgb = ocio_gamut_compress0(outColor.rgb, outColor.r, JMGcusp, reachMaxM);
    }

    // Add JMh to RGB

    {
      vec3 JMh = outColor.rgb;
      vec3 Aab;
      {
        Aab.r = pow(JMh.r * 0.00999999978, 0.879464149);
        Aab.g = JMh.g * cos_hr;
        Aab.b = JMh.g * sin_hr;
      }
      {
        vec3 rgb_a = mat3(0.0323680304, 0.0323680304, 0.0323680304, 2.07657631e-05, -4.10250432e-05, -1.01296409e-05, 1.3260621e-05, -1.20174373e-05, -0.000290076074) * Aab.rgb;
        vec3 rgb_a_lim = min( abs(rgb_a), vec3(0.99000001, 0.99000001, 0.99000001) );
        vec3 lms = sign(rgb_a) * pow( 27.1299992 * rgb_a_lim / (1.0f - rgb_a_lim), vec3(2.38095236, 2.38095236, 2.38095236));
        JMh.rgb = mat3(7.45048428, -1.47506738, 0.0106288651, -6.13018274, 3.11835718, -0.3185727, -0.0603808463, -0.383369029, 1.56786489) * lms;
      }
      outColor.rgb = JMh;
    }
  }

  // Add Range processing

  {
    // The inverse CAM matrix above returns Rec.709 in units of 100 nits.
    // Limit in the calibrated display gamut before grading in Rec.709.
    vec3 target = display_primaries(outColor.rgb, cmd.color_space) * cmd.aces_reference_scale;
    outColor.rgb = display_to_rec709(clamp(target, vec3(0.0), vec3(params.output_max_value)), cmd.color_space);
  }

  return outColor;
}

vec4 aces2_output(vec4 inPixel)
{
  return aces2_output_ex(inPixel, false);
}
