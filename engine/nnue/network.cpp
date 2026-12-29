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

#include "network.hpp"

#include "incbin.h"

extern "C" {
	INCBIN(network_weights, NNUE_PATH);
}

void Network::load() {
	char *ptr = (char *)gnetwork_weightsData;

	memcpy(accumulator_weights, ptr, sizeof(accumulator_weights));
	ptr += sizeof(accumulator_weights);

	memcpy(threat_weights, ptr, sizeof(threat_weights));
	ptr += sizeof(threat_weights);

	memcpy(accumulator_biases, ptr, sizeof(accumulator_biases));
	ptr += sizeof(accumulator_biases);

	memcpy(l1_weights, ptr, sizeof(l1_weights));
	ptr += sizeof(l1_weights);

	memcpy(l1_biases, ptr, sizeof(l1_biases));
	ptr += sizeof(l1_biases);

	for (int i = 0; i < NBUCKETS; i++) {
		for (int j = 0; j < L3_SIZE; j++) {
			for (int k = 0; k < L2_SIZE * 2; k++) {
				memcpy(&l2_weights[i][k][j], ptr, 4);
				ptr += 4;
			}
		}
	}

	memcpy(l2_biases, ptr, sizeof(l2_biases));
	ptr += sizeof(l2_biases);

	for (int i = 0; i < NBUCKETS; i++) {
		for (int j = 0; j < L4_SIZE; j++) {
			for (int k = 0; k < L3_SIZE; k++) {
				memcpy(&l3_weights[i][k][j], ptr, 4);
				ptr += 4;
			}
		}
	}

	memcpy(l3_biases, ptr, sizeof(l3_biases));
	ptr += sizeof(l3_biases);

	memcpy(output_weights, ptr, sizeof(output_weights));
	ptr += sizeof(output_weights);

	memcpy(&output_biases, ptr, sizeof(output_biases));
	ptr += sizeof(output_biases);
}

int calculate_index(Square sq, PieceType pt, bool side, bool perspective, int nbucket) {
	if (nbucket & 1) {
		// Flip the square
		sq = (Square)(sq ^ 7);
	}
	nbucket /= 2;
	if (perspective) {
		side = !side;
		sq = (Square)(sq ^ 56);
	}
	return nbucket * INPUT_SIZE + side * 64 * 6 + pt * 64 + sq;
}

int32_t nnue_eval(const Network &net, const Accumulator &stm, const Accumulator &ntm, const Accumulator &stm_threats, const Accumulator &ntm_threats, uint8_t nbucket) {
	const ivec zero = simd::setzero_ivec();
	const ivec clip = simd::broadcast_i16(QA);
	const fvec f_zero = simd::setzero_fvec();
	const fvec f_clip = simd::broadcast_f32(1.0f);
	const fvec div = simd::broadcast_f32(1.0f / (QA * QA * QB / 256.0f));

	alignas(64) uint8_t l1[L1_SIZE];
	alignas(64) int32_t l2i[L2_SIZE];
	alignas(64) float l2[L2_SIZE * 2];
	alignas(64) float l3[L3_SIZE];
	alignas(64) float l4[L4_SIZE];

	// Pairwise mul
	for (int i = 0; i < L1_SIZE / 2; i += BYTES_PER_VEC) {
		ivec stm_pair[2], ntm_pair[2];
		for (int j = 0; j < 2; j++) {
			int offset = i + j * SHORTS_PER_VEC;
			ivec stm_val1 = simd::load_ivec((const ivec *)&stm.val[offset]);
			ivec stm_val2 = simd::load_ivec((const ivec *)&stm.val[offset + L1_SIZE / 2]);
			ivec ntm_val1 = simd::load_ivec((const ivec *)&ntm.val[offset]);
			ivec ntm_val2 = simd::load_ivec((const ivec *)&ntm.val[offset + L1_SIZE / 2]);

			// Combine PSQT and threats before clipping
			stm_val1 = simd::add_i16(stm_val1, simd::load_ivec((const ivec *)&stm_threats.val[offset]));
			stm_val2 = simd::add_i16(stm_val2, simd::load_ivec((const ivec *)&stm_threats.val[offset + L1_SIZE / 2]));
			ntm_val1 = simd::add_i16(ntm_val1, simd::load_ivec((const ivec *)&ntm_threats.val[offset]));
			ntm_val2 = simd::add_i16(ntm_val2, simd::load_ivec((const ivec *)&ntm_threats.val[offset + L1_SIZE / 2]));

			// Packing clamps negative products to zero, so only the first factor needs a lower bound
			stm_val1 = simd::clamp_i16(stm_val1, zero, clip);
			stm_val2 = simd::min_i16(stm_val2, clip);

			ntm_val1 = simd::clamp_i16(ntm_val1, zero, clip);
			ntm_val2 = simd::min_i16(ntm_val2, clip);

			stm_pair[j] = simd::shift_mulhi(stm_val1, stm_val2);
			ntm_pair[j] = simd::shift_mulhi(ntm_val1, ntm_val2);
		}

		simd::store_i16_u8(&l1[i], stm_pair[0], stm_pair[1]);
		simd::store_i16_u8(&l1[i + L1_SIZE / 2], ntm_pair[0], ntm_pair[1]);
	}

	for (int i = 0; i < L2_SIZE; i += L1_UNROLL) {
		ivec sums[L1_UNROLL];
		for (int j = 0; j < L1_UNROLL; j++)
			sums[j] = zero;

		for (int j = 0; j < L1_SIZE; j += BYTES_PER_VEC) {
			ivec val = simd::load_ivec((ivec *)&l1[j]);

			for (int k = 0; k < L1_UNROLL; k++) {
				ivec weight = simd::load_ivec((ivec *)&net.l1_weights[nbucket][i + k][j]);
				sums[k] = simd::accdp_u8i8_i32(val, weight, sums[k]);
			}
		}

		for (int j = 0; j < L1_UNROLL; j++)
			l2i[i + j] = simd::reduce_add_epi32(sums[j]);
	}

	// Convert l2 into a proper float array
	for (int i = 0; i < L2_SIZE; i += FLOATS_PER_VEC) {
		// using the raw values, do dual activation
		// val is activated with CReLU and val2 with CSReLU
		ivec i_val = simd::load_ivec((ivec *)&l2i[i]);
		fvec val = simd::cvt_i32_f32(i_val);

		fvec bias = simd::load_fvec(&net.l1_biases[nbucket][i]);

		val = simd::fma_f32(val, div, bias);

		fvec val2 = simd::mul_f32(val, val); // note that order is changed for dual activation (CSReLU)

		val = simd::clamp_f32(val, f_zero, f_clip);
		val2 = simd::clamp_f32(val2, f_zero, f_clip);

		simd::store_f32(&l2[i], val);
		simd::store_f32(&l2[i + L2_SIZE], val2);
	}

	for (int i = 0; i < L3_SIZE; i += FLOATS_PER_VEC * L2_UNROLL) {
		fvec sums[L2_UNROLL];
		for (int j = 0; j < L2_UNROLL; j++)
			sums[j] = simd::load_fvec(&net.l2_biases[nbucket][i + j * FLOATS_PER_VEC]);

		for (int j = 0; j < L2_SIZE * 2; j++) {
			fvec val = simd::broadcast_f32(l2[j]);

			for (int k = 0; k < L2_UNROLL; k++) {
				fvec weight = simd::load_fvec(&net.l2_weights[nbucket][j][i + k * FLOATS_PER_VEC]);
				sums[k] = simd::fma_f32(val, weight, sums[k]);
			}
		}

		for (int j = 0; j < L2_UNROLL; j++) {
			fvec val = simd::clamp_f32(sums[j], f_zero, f_clip);
			simd::store_f32(&l3[i + j * FLOATS_PER_VEC], simd::mul_f32(val, val)); // CSReLU
		}
	}

	for (int i = 0; i < L4_SIZE; i += FLOATS_PER_VEC * L4_UNROLL) {
		fvec sums[L4_UNROLL];
		for (int j = 0; j < L4_UNROLL; j++)
			sums[j] = simd::load_fvec(&net.l3_biases[nbucket][i + j * FLOATS_PER_VEC]);

		for (int j = 0; j < L3_SIZE; j++) {
			fvec val = simd::broadcast_f32(l3[j]);

			for (int k = 0; k < L4_UNROLL; k++) {
				fvec weight = simd::load_fvec(&net.l3_weights[nbucket][j][i + k * FLOATS_PER_VEC]);
				sums[k] = simd::fma_f32(val, weight, sums[k]);
			}
		}

		for (int j = 0; j < L4_UNROLL; j++)
			simd::store_f32(&l4[i + j * FLOATS_PER_VEC], sums[j]);
	}

	fvec sums[L4_UNROLL];
	for (int i = 0; i < L4_UNROLL; i++)
		sums[i] = f_zero;

	for (int i = 0; i < L4_SIZE; i += FLOATS_PER_VEC) {
		fvec val = simd::load_fvec(&l4[i]);

		val = simd::clamp_f32(val, f_zero, f_clip);

		fvec weight = simd::load_fvec(&net.output_weights[nbucket][i]);

		int idx = i / FLOATS_PER_VEC % L4_UNROLL;
		sums[idx] = simd::fma_f32(simd::mul_f32(val, val), weight, sums[idx]);
	}

	int num = L4_UNROLL;
	while (num > 1) {
		num /= 2;
		for (int i = 0; i < num; i++)
			sums[i] = simd::add_f32(sums[i], sums[i + num]);
	}

	float score = simd::reduce_add_ps(sums[0]) + net.output_biases[nbucket];

	return score * SCALE;
}
