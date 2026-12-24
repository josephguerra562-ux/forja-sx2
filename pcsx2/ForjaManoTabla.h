// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: all of them (ForjaMano.h says how they are).
#pragma once

#include "ForjaMano.h"
#include "ForjaManoArbol.h"
#include "ForjaManoChoque.h"
#include "ForjaManoEfectos.h"
#include "ForjaManoFpu.h"
#include "ForjaManoMatrices.h"
#include "ForjaManoTablas.h"
#include "ForjaManoTextos.h"

namespace ForjaMano
{
	inline constexpr Funcion FUNCIONES[] = {
		{"the tree of collision boxes", CHOQUE_1, CHOQUE_2, EsChoque, HazChoque, 1, true},
		// 517 in the app
		{"a bone between two keys", POSE_1, POSE_2, EsPose, HazPose, 2, true},
		{"the script machine", GUION_1, GUION_2, EsGuion, HazGuion, 4, true},
		{"the script machine: its loop", GUION_LAZO_1, GUION_LAZO_2, EsGuionLazo, HazGuionLazo, 4, true},
		{"the script machine: back from the game", GUION_VUELVE_1, GUION_VUELVE_2, EsGuionVuelve, HazGuionVuelve, 4, true},
		{"the two keys around a time", CLAVES_1, CLAVES_2, EsClaves, HazClaves, 8, false},
		{"the two keys around a time, from the middle", CLAVES_LAZO_1, CLAVES_LAZO_2, EsClavesLazo, HazClavesLazo, 8, false},
		{"is it in the short lists", ESTA_1, ESTA_2, EsEsta, HazEsta, 16, false},
		{"moving spheres against a tree of boxes", BARRIDO_1, BARRIDO_2, EsBarrido, HazBarrido, 32, true},
		{"on to the next piece of a path", textos::PASO_1, textos::PASO_2, textos::EsPaso, textos::HazPaso, 64, false},
		{"a copy of a path's piece", textos::PIEZA_1, textos::PIEZA_2, textos::EsPieza, textos::HazPieza, 64, false},
		{"a sphere on its way against a triangle", TRIANGULO_1, TRIANGULO_2, EsTriangulo, HazTriangulo, 128, true},
		{"a sphere on its way against a box", CAJA_1, CAJA_2, EsCaja, HazCaja, 256, true},
		{"a path in the tree of actions", CAMINO_1, CAMINO_2, EsCamino, HazCamino, 512, false},
		{"a path in the tree of actions, half way", CAMINO_HIJO_1, CAMINO_HIJO_2, EsCaminoHijo, HazCaminoHijo, 512, false},
	};
	inline constexpr int MAX_FUNCIONES = 32;
	static_assert(sizeof FUNCIONES / sizeof FUNCIONES[0] <= MAX_FUNCIONES);
} // namespace ForjaMano
