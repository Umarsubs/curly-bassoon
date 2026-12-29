// cod_pose_math.h - KisakCOD pose math, ported verbatim.
//
// Sources (read as text, formulas copied 1:1, only the namespace
// and `inline` added; iassert/IS_NAN checks dropped):
//   DObjAnimMat / DObjSkelMat  KisakCOD src/xanim/dobj.h:36,61
//   ConvertQuatToMat           src/universal/com_math.cpp:2463
//   MatrixTransformVectorQuatTransEquals  com_math.cpp:2381
//   QuatMultiplyEquals         com_math.cpp:2395
//   ConvertQuatToSkelMat       com_math.cpp:3315
//   ConvertQuatToInverseSkelMat com_math.cpp:3367
//   R_MultiplySkelMat          src/gfx_d3d/r_model_skin.cpp:17
// Vec3Scale(v, s, out) is out[i] = v[i] * s (q_shared.h).
//
// The CodRetail pose path uses ONLY these functions on raw
// float[4]/float[3] data. No engine Quat::Rotate, QuatToMat4,
// TransformPoint or Mat4 arithmetic: those conventions differ
// (standard Rotate is the inverse of the CoD axis transform, and
// normalising a quat before ConvertQuatToMat discards the
// transWeight = 2/|quat|^2 scaling retail relies on).
#pragma once
#include <cstddef>

namespace ne::cod {

struct DObjAnimMat // sizeof=0x20
{
    float quat[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float trans[3] = {0.0f, 0.0f, 0.0f};
    float transWeight = 0.0f;
};
static_assert(sizeof(DObjAnimMat) == 32);

struct DObjSkelMat // sizeof=0x40
{
    float axis[3][4] = {};
    float origin[4] = {}; // trans, origin[3] = 1
};
static_assert(sizeof(DObjSkelMat) == 64);

inline void ConvertQuatToMat(const DObjAnimMat *mat, float (*axis)[3])
{
    float scaledQuat[3];

    float yy;
    float xy;
    float zz;
    float zw;
    float yw;
    float xz;
    float yz;
    float xx;
    float xw;

    scaledQuat[0] = mat->quat[0] * mat->transWeight;
    scaledQuat[1] = mat->quat[1] * mat->transWeight;
    scaledQuat[2] = mat->quat[2] * mat->transWeight;

    xx = scaledQuat[0] * mat->quat[0];
    xy = scaledQuat[0] * mat->quat[1];
    xz = scaledQuat[0] * mat->quat[2];
    xw = scaledQuat[0] * mat->quat[3];

    yy = scaledQuat[1] * mat->quat[1];
    yz = scaledQuat[1] * mat->quat[2];
    yw = scaledQuat[1] * mat->quat[3];

    zz = scaledQuat[2] * mat->quat[2];
    zw = scaledQuat[2] * mat->quat[3];

    (*axis)[0] = 1.0f - (float)(yy + zz);
    (*axis)[1] = xy + zw;
    (*axis)[2] = xz - yw;
    (*axis)[3] = xy - zw;
    (*axis)[4] = 1.0f - (float)(xx + zz);
    (*axis)[5] = yz + xw;
    (*axis)[6] = xz + yw;
    (*axis)[7] = yz - xw;
    (*axis)[8] = 1.0f - (float)(xx + yy);
}

inline void MatrixTransformVectorQuatTransEquals(const DObjAnimMat *in, float *inout)
{
    float temp;
    float temp_4;
    float axis[3][3];

    ConvertQuatToMat(in, axis);
    temp =     (inout[0] * axis[0][0]) + (inout[1] * axis[1][0]) + (inout[2] * axis[2][0]) + in->trans[0];
    temp_4 =   (inout[0] * axis[0][1]) + (inout[1] * axis[1][1]) + (inout[2] * axis[2][1]) + in->trans[1];
    inout[2] = (inout[0] * axis[0][2]) + (inout[1] * axis[1][2]) + (inout[2] * axis[2][2]) + in->trans[2];
    inout[0] = temp;
    inout[1] = temp_4;
}

inline void QuatMultiplyEquals(const float *in, float *inout)
{
    float temp[3];

    temp[0] = (float)((float)((float)(inout[1] * in[3]) - (float)(inout[2] * in[0])) + (float)(inout[3] * in[1])) + (float)(inout[0] * in[2]);
    temp[1] = (float)((float)((float)(inout[2] * in[3]) + (float)(inout[1] * in[0])) - (float)(inout[0] * in[1])) + (float)(inout[3] * in[2]);
    temp[2] = (float)((float)((float)(inout[3] * in[3]) - (float)(inout[0] * in[0])) - (float)(inout[1] * in[1])) - (float)(inout[2] * in[2]);
    inout[0] = (float)((float)((float)(inout[0] * in[3]) + (float)(inout[3] * in[0])) + (float)(inout[2] * in[1])) - (float)(inout[1] * in[2]);
    inout[1] = temp[0];
    inout[2] = temp[1];
    inout[3] = temp[2];
}

inline void ConvertQuatToSkelMat(const DObjAnimMat *const mat, DObjSkelMat *skelMat)
{
    float scaledQuat[3];

    float yy;
    float xy;
    float zz;
    float zw;
    float yw;
    float xz;
    float yz;
    float xx;
    float xw;

    scaledQuat[0] = mat->quat[0] * mat->transWeight;
    scaledQuat[1] = mat->quat[1] * mat->transWeight;
    scaledQuat[2] = mat->quat[2] * mat->transWeight;

    xx = scaledQuat[0] * mat->quat[0];
    xy = scaledQuat[0] * mat->quat[1];
    xz = scaledQuat[0] * mat->quat[2];
    xw = scaledQuat[0] * mat->quat[3];

    yy = scaledQuat[1] * mat->quat[1];
    yz = scaledQuat[1] * mat->quat[2];
    yw = scaledQuat[1] * mat->quat[3];

    zz = scaledQuat[2] * mat->quat[2];
    zw = scaledQuat[2] * mat->quat[3];

    skelMat->axis[0][0] = 1.0f - (float)(yy + zz);
    skelMat->axis[0][1] = xy + zw;
    skelMat->axis[0][2] = xz - yw;
    skelMat->axis[0][3] = 0.0f;

    skelMat->axis[1][0] = xy - zw;
    skelMat->axis[1][1] = 1.0f - (float)(xx + zz);
    skelMat->axis[1][2] = yz + xw;
    skelMat->axis[1][3] = 0.0f;

    skelMat->axis[2][0] = xz + yw;
    skelMat->axis[2][1] = yz - xw;
    skelMat->axis[2][2] = 1.0f - (float)(xx + yy);
    skelMat->axis[2][3] = 0.0f;

    skelMat->origin[0] = mat->trans[0];
    skelMat->origin[1] = mat->trans[1];
    skelMat->origin[2] = mat->trans[2];
    skelMat->origin[3] = 1.0f;
}

inline void ConvertQuatToInverseSkelMat(const DObjAnimMat *const mat, DObjSkelMat *skelMat)
{
    double scaledQuat[3];
    double inverseAxis[3][3];

    double yy;
    double xy;
    double zz;
    double zw;
    double yw;
    double xz;
    double yz;
    double xx;
    double xw;

    scaledQuat[0] = (double)mat->transWeight * (double)mat->quat[0];
    scaledQuat[1] = (double)mat->transWeight * (double)mat->quat[1];
    scaledQuat[2] = (double)mat->transWeight * (double)mat->quat[2];

    xx = scaledQuat[0] * (double)mat->quat[0];
    xy = scaledQuat[0] * (double)mat->quat[1];
    xz = scaledQuat[0] * (double)mat->quat[2];
    xw = scaledQuat[0] * (double)mat->quat[3];

    yy = scaledQuat[1] * (double)mat->quat[1];
    yz = scaledQuat[1] * (double)mat->quat[2];
    yw = scaledQuat[1] * (double)mat->quat[3];

    zz = scaledQuat[2] * (double)mat->quat[2];
    zw = scaledQuat[2] * (double)mat->quat[3];

    inverseAxis[0][0] = 1.0 - (yy + zz);
    inverseAxis[0][1] = xy - zw;
    inverseAxis[0][2] = xz + yw;
    inverseAxis[1][0] = xy + zw;
    inverseAxis[1][1] = 1.0 - (xx + zz);
    inverseAxis[1][2] = yz - xw;
    inverseAxis[2][0] = xz - yw;
    inverseAxis[2][1] = yz + xw;
    inverseAxis[2][2] = 1.0 - (xx + yy);

    skelMat->axis[0][0] = (float)inverseAxis[0][0];
    skelMat->axis[0][1] = (float)inverseAxis[0][1];
    skelMat->axis[0][2] = (float)inverseAxis[0][2];
    skelMat->axis[0][3] = 0.0f;

    skelMat->axis[1][0] = (float)inverseAxis[1][0];
    skelMat->axis[1][1] = (float)inverseAxis[1][1];
    skelMat->axis[1][2] = (float)inverseAxis[1][2];
    skelMat->axis[1][3] = 0.0f;

    skelMat->axis[2][0] = (float)inverseAxis[2][0];
    skelMat->axis[2][1] = (float)inverseAxis[2][1];
    skelMat->axis[2][2] = (float)inverseAxis[2][2];
    skelMat->axis[2][3] = 0.0f;

    skelMat->origin[0] = (float)(-((double)mat->trans[0] * inverseAxis[0][0]
        + (double)mat->trans[1] * inverseAxis[1][0]
        + (double)mat->trans[2] * inverseAxis[2][0]));
    skelMat->origin[1] = (float)(-((double)mat->trans[0] * inverseAxis[0][1]
        + (double)mat->trans[1] * inverseAxis[1][1]
        + (double)mat->trans[2] * inverseAxis[2][1]));
    skelMat->origin[2] = (float)(-((double)mat->trans[0] * inverseAxis[0][2]
        + (double)mat->trans[1] * inverseAxis[1][2]
        + (double)mat->trans[2] * inverseAxis[2][2]));
    skelMat->origin[3] = 1.0f;
}

// r_model_skin.cpp:17 (static there; skinning bone matrix =
// R_MultiplySkelMat(invBaseMat, skelMat), r_model_skin.cpp:112).
inline void R_MultiplySkelMat(const DObjSkelMat *mat0, const DObjSkelMat *mat1, DObjSkelMat *out)
{
    out->axis[0][0] = mat0->axis[0][0] * mat1->axis[0][0]
        + mat0->axis[0][1] * mat1->axis[1][0]
        + mat0->axis[0][2] * mat1->axis[2][0];
    out->axis[0][1] = mat0->axis[0][0] * mat1->axis[0][1]
        + mat0->axis[0][1] * mat1->axis[1][1]
        + mat0->axis[0][2] * mat1->axis[2][1];
    out->axis[0][2] = mat0->axis[0][0] * mat1->axis[0][2]
        + mat0->axis[0][1] * mat1->axis[1][2]
        + mat0->axis[0][2] * mat1->axis[2][2];
    out->axis[1][0] = mat0->axis[1][0] * mat1->axis[0][0]
        + mat0->axis[1][1] * mat1->axis[1][0]
        + mat0->axis[1][2] * mat1->axis[2][0];
    out->axis[1][1] = mat0->axis[1][0] * mat1->axis[0][1]
        + mat0->axis[1][1] * mat1->axis[1][1]
        + mat0->axis[1][2] * mat1->axis[2][1];
    out->axis[1][2] = mat0->axis[1][0] * mat1->axis[0][2]
        + mat0->axis[1][1] * mat1->axis[1][2]
        + mat0->axis[1][2] * mat1->axis[2][2];
    out->axis[2][0] = mat0->axis[2][0] * mat1->axis[0][0]
        + mat0->axis[2][1] * mat1->axis[1][0]
        + mat0->axis[2][2] * mat1->axis[2][0];
    out->axis[2][1] = mat0->axis[2][0] * mat1->axis[0][1]
        + mat0->axis[2][1] * mat1->axis[1][1]
        + mat0->axis[2][2] * mat1->axis[2][1];
    out->axis[2][2] = mat0->axis[2][0] * mat1->axis[0][2]
        + mat0->axis[2][1] * mat1->axis[1][2]
        + mat0->axis[2][2] * mat1->axis[2][2];
    out->origin[0] = mat0->origin[0] * mat1->axis[0][0]
        + mat0->origin[1] * mat1->axis[1][0]
        + mat0->origin[2] * mat1->axis[2][0]
        + mat1->origin[0];
    out->origin[1] = mat0->origin[0] * mat1->axis[0][1]
        + mat0->origin[1] * mat1->axis[1][1]
        + mat0->origin[2] * mat1->axis[2][1]
        + mat1->origin[1];
    out->origin[2] = mat0->origin[0] * mat1->axis[0][2]
        + mat0->origin[1] * mat1->axis[1][2]
        + mat0->origin[2] * mat1->axis[2][2]
        + mat1->origin[2];
}

} // namespace ne::cod
