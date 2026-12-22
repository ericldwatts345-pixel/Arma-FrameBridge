/* Camera values AMD FSR needs (near, far, vertical FOV, position, axes), taken from the game's view-projection alone
   (row-major, clip = M x [x y z 1], D3D depth 0..1, the bridge's FgbShared.vp). With P x V and V's rows right / up /
   forward: row 0 = sx * right (+ off-centre forward), row 1 = sy * up (+ ...), row 2 = A * forward + (0 0 0 B),
   row 3 = forward. A whole-matrix scale cancels (everything is measured against |row 3|). Checked by camtest.c. */
#pragma once
#include <math.h>

typedef struct { float nearz, farz, fov_y, pos[3], right[3], up[3], fwd[3]; } CamVp;

static inline int cam_from_vp(const float *m, CamVp *c)
{
    const float *r0 = m, *r1 = m + 4, *r2 = m + 8, *r3 = m + 12;
    float s = sqrtf(r3[0] * r3[0] + r3[1] * r3[1] + r3[2] * r3[2]);
    float l0 = sqrtf(r0[0] * r0[0] + r0[1] * r0[1] + r0[2] * r0[2]), l1 = sqrtf(r1[0] * r1[0] + r1[1] * r1[1] + r1[2] * r1[2]);
    if (s < 1e-20f || l0 < 1e-20f || l1 < 1e-20f) return 0;
    double a = ((double)r2[0] * r3[0] + (double)r2[1] * r3[1] + (double)r2[2] * r3[2]) / ((double)r3[0]*r3[0]+(double)r3[1]*r3[1]+(double)r3[2]*r3[2]);   /* depth scale A */
    double b = (r2[3] - a * r3[3]) / s;                                     /* depth offset B (double: far needs 1 - A) */
    if (!(a >= 1 && b < 0)) return 0;
    /* At infinite far, D3D's depth coefficient is exactly one. Give the SDK
       a finite bound one float step away so this does not reset every frame. */
    if (a == 1) a = 1.00000011920928955078125;
    c->nearz = (float)(-b / a); c->farz = (float)(b / (1 - a));
    c->fov_y = 2 * atanf(s / l1);
    for (int i = 0; i < 3; i++) { c->right[i] = r0[i] / l0; c->up[i] = r1[i] / l1; c->fwd[i] = r3[i] / s; }
    /* the eye is where clip x, y and w are 0: rows 0, 1, 3 . [p 1] = 0 (Cramer) */
    const float *e[3] = { r0, r1, r3 };
    float det = e[0][0] * (e[1][1] * e[2][2] - e[1][2] * e[2][1]) - e[0][1] * (e[1][0] * e[2][2] - e[1][2] * e[2][0]) +
                e[0][2] * (e[1][0] * e[2][1] - e[1][1] * e[2][0]);
    if (fabsf(det) < 1e-30f) return 0;
    for (int k = 0; k < 3; k++) {
        float t[3][3];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) t[i][j] = j == k ? -e[i][3] : e[i][j];
        c->pos[k] = (t[0][0] * (t[1][1] * t[2][2] - t[1][2] * t[2][1]) - t[0][1] * (t[1][0] * t[2][2] - t[1][2] * t[2][0]) +
                     t[0][2] * (t[1][0] * t[2][1] - t[1][1] * t[2][0])) / det;
    }
    return c->nearz > 0 && c->farz > c->nearz;
}

/* Streamline uses row vectors. Remove the forward component from each
   screen axis so asymmetric projections retain their optical center. */
typedef struct { CamVp camera; float proj[16], inv[16], aspect; } SceneProjection;
static inline int scene_projection(const float *m, SceneProjection *out)
{
    SceneProjection p;
    for (int i=0;i<16;i++) p.proj[i]=p.inv[i]=0;
    for (int i=0;i<16;i++) if (!isfinite(m[i])) return 0;
    if (!cam_from_vp(m,&p.camera)) return 0;
    CamVp *c = &p.camera;
    if (!(c->nearz > 0 && c->farz > c->nearz && isfinite(c->farz))) return 0;
    float scale = sqrtf(m[12]*m[12]+m[13]*m[13]+m[14]*m[14]);
    for (int i=0;i<2;i++) {
        float *axis = i ? c->up : c->right;
        float off=0, len=0;
        for (int j=0;j<3;j++) off += m[4*i+j]*c->fwd[j]/scale;
        for (int j=0;j<3;j++) {
            axis[j] = m[4*i+j]/scale - off*c->fwd[j];
            len += axis[j]*axis[j];
        }
        len = sqrtf(len);
        if (!(len > .01f && len < 1000 && fabsf(off)<2)) return 0;
        for (int j=0;j<3;j++) axis[j] /= len;
        p.proj[i*5] = len; p.proj[8+i] = off;
        p.inv[i*5] = 1/len; p.inv[12+i] = -off/len;
    }
    float dot=0;
    for (int j=0;j<3;j++) {
        if (!isfinite(c->pos[j])) return 0;
        dot += c->right[j]*c->up[j];
    }
    if (fabsf(dot) > .005f) return 0;
    c->fov_y = 2*atanf(1/p.proj[5]);
    p.aspect = p.proj[5]/p.proj[0];
    float a=c->farz/(c->farz-c->nearz), b=-a*c->nearz;
    p.proj[10]=a; p.proj[11]=1; p.proj[14]=b;
    p.inv[11]=1/b; p.inv[14]=1; p.inv[15]=-a/b;
    for (int i=0;i<16;i++) if (!isfinite(p.proj[i]) || !isfinite(p.inv[i])) return 0;
    *out=p;
    return 1;
}
