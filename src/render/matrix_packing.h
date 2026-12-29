// matrix_packing.h - CPU<->HLSL matrix contract (portable, testable).
//
// Every CPU matrix in the engine is row-major storage with
// row-vector math: clip = mul(float4(pos, 1), world * viewProj)
// in HLSL, translation in m[3][0..2]. HLSL constant buffers pack
// matrices column-major BY DEFAULT, so uploading the raw bytes
// without D3DCOMPILE_PACK_MATRIX_ROW_MAJOR makes the shader read
// every matrix transposed. That was the 2026-12-28 in-game bug:
// giant warped grey/blue triangles filling the parachute view and
// an invisible lobby character, while 2D UI (no matrices) was fine.
//
// shader.h compiles every program with this flag; the static_assert
// there ties this value to the real D3D constant.
#pragma once

#include <cstdint>

namespace ne::render {

// == D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (d3dcompiler.h).
inline constexpr uint32_t kHlslPackMatrixRowMajorFlag = 1u << 3;

} // namespace ne::render
