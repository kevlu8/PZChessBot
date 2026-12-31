/*
 * PZChessBot, a UCI chess engine
 * Copyright (C) 2026 Kevin Lu and William Ma
 *
 * PZChessBot is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * PZChessBot is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with PZChessBot. If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "simd.hpp"

#if defined(TARGET_ARM_DOTPROD)

namespace simd {
	ivec setzero_ivec() {
		return (ivec)vdupq_n_u32(0);
	}

	fvec setzero_fvec() {
		return vdupq_n_f32(0.0f);
	}

	ivec broadcast_i16(int16_t x) {
		return vdupq_n_s16(x);
	}

	fvec broadcast_f32(float x) {
		return vdupq_n_f32(x);
	}

	ivec load_ivec(const ivec *p) {
		return vld1q_s16((int16_t *)p);
	}

	fvec load_fvec(const float *p) {
		return vld1q_f32(p);
	}

	ivec add_i16(ivec a, ivec b) {
		return vaddq_s16(a, b);
	}

	ivec sub_i16(ivec a, ivec b) {
		return vsubq_s16(a, b);
	}

	ivec load_i8_i16(const int8_t *p) {
		return vmovl_s8(vld1_s8(p));
	}

	void store_ivec(ivec *p, ivec v) {
		vst1q_s16((int16_t *)p, v);
	}

	ivec min_i16(ivec a, ivec b) {
		return vminq_s16(a, b);
	}

	ivec clamp_i16(ivec x, ivec lo, ivec hi) {
		x = vmaxq_s16(x, lo);
		x = vminq_s16(x, hi);
		return x;
	}

	fvec clamp_f32(fvec x, fvec lo, fvec hi) {
		x = vmaxq_f32(x, lo);
		x = vminq_f32(x, hi);
		return x;
	}

	ivec shift_mulhi(ivec a, ivec b) {
		a = vshlq_n_s16(a, 7);
		return vqrdmulhq_s16(a, b);
	}

	ivec accdp_u8i8_i32(ivec a, ivec b, ivec c) {
#if defined(__ARM_FEATURE_MATMUL_INT8)
		return (ivec)vusdotq_s32((int32x4_t)c, (uint8x16_t)a, (int8x16_t)b);
#else
		// Map unsigned activations to signed bytes by subtracting 128
		const int8x16_t offset = vdupq_n_s8(-128);
		int8x16_t val = veorq_s8((int8x16_t)a, offset);
		int8x16_t weight = (int8x16_t)b;
		// Subtract the dot product of the offset to restore the unsigned sum
		int32x4_t correction = vdotq_s32(vdupq_n_s32(0), offset, weight);
		int32x4_t acc = vsubq_s32((int32x4_t)c, correction);
		return (ivec)vdotq_s32(acc, val, weight);
#endif
	}

	fvec cvt_i32_f32(ivec v) {
		return vcvtq_f32_s32((int32x4_t)v);
	}

	fvec fma_f32(fvec a, fvec b, fvec c) {
		return vfmaq_f32(c, a, b);
	}

	fvec mul_f32(fvec a, fvec b) {
		return vmulq_f32(a, b);
	}

	fvec add_f32(fvec a, fvec b) {
		return vaddq_f32(a, b);
	}

	void store_f32(float *p, fvec v) {
		return vst1q_f32(p, v);
	}

	void store_i16_u8(uint8_t *p, ivec a, ivec b) {
		vst1q_u8(p, vcombine_u8(vqmovun_s16(a), vqmovun_s16(b)));
	}

	float reduce_add_ps(fvec v) {
		float32x2_t lo = vget_low_f32(v);
		float32x2_t hi = vget_high_f32(v);

		float32x2_t sum = vpadd_f32(lo, hi);
		sum = vpadd_f32(sum, sum);
		return vget_lane_f32(sum, 0);
	}

	int32_t reduce_add_epi32(ivec v) {
		return vaddvq_s32((int32x4_t)v);
	}
}

#endif
